'use strict';
// One board design from its files: Gerber layers + BOM + PnP -> pads, parts, outline, fiducial candidates.
//   buildDesign(files, overrides, opts) where files = [{ name, data: Buffer }]
// All output coordinates are board coordinates in mm: (0, 0) = lower left corner of the outline.
const { parseGerber, layerKind } = require('./gerber');
const { decodeText, readBom, readPnp, tableKind } = require('./table');
const { xlsxToCsv } = require('./xlsx');

// Expected pad count from a footprint name (null = can't tell)
function expectedPads(footprint) {
  const f = String(footprint || '').toUpperCase();
  if (!f) return null;
  let m;
  // Through-hole parts have no paste pads (and are not placed by the machine)
  if (/(^|[^A-Z])(THT|TH|DIP|PDIP)([^A-Z]|$)|PINHEADER|PIN_HEADER|PINSOCKET|TERMINALBLOCK/.test(f)) return 0;
  // "_" and "-" separate words in EasyEDA / KiCad names (SOT-23-6_L2.9-W1.6, SMA_L4.3), so no \b here
  if ((m = /SOT-?23-(\d)(?![0-9])/.exec(f))) return +m[1];
  if (/SOT-?23(?![0-9])|SOT-?323|SOT-?416|SOT-?523/.test(f)) return 3;
  if ((m = /SC-?70-(\d)(?![0-9])/.exec(f))) return +m[1];
  if (/SC-?70(?![0-9])/.test(f)) return 3;
  if (/SOT-?223/.test(f)) return 4;
  if (/SOT-?89/.test(f)) return 3;
  if ((m = /(?:SOIC|SOP|SSOP|TSSOP|MSOP|VSSOP|QFN|DFN|QFP|LQFP|TQFP|HTSSOP|WSON|SON|VQFN|UQFN|TSOT)-?(\d{1,3})/.exec(f))) {
    const n = +m[1];
    return /QFN|DFN|SON|WSON/.test(f) && /EP|PAD|THERMAL/.test(f) ? n + 1 : n;
  }
  if (/(^|[^0-9])(01005|0201|0402|0603|0805|1206|1210|1812|2010|2512)([^0-9]|$)/.test(f)) return 2;
  if (/SOD-?\d+|(^|[^A-Z])SM[ABC](?![A-Z0-9])|DO-?214|MELF|MINIMELF/.test(f)) return 2;
  return null;
}

// Pads -> parts, in two steps:
// 1. Pattern: parts with the same footprint have the same pads around their centre (turned by their rotation).
//    The pattern is learnt from the parts of a footprint that agree with each other; then every part of that
//    footprint claims the pads at its pattern positions first (the ends of a repeating row get back the pads a
//    neighbour without paste pads took).
// 2. Distance: the rest goes to the closest part, closest pairs first; a part takes no more pads than its
//    footprint name says (0603 = 2 ...), and a part with a learnt pattern takes no more. Fiducials take none.
// Returns Map footprint -> pad count of the learnt pattern.
function assignPads(parts, pads, maxPadDist) {
  const TOL = 0.3; // mm, pattern pad position
  const top = parts.map((p, i) => ({ p, i })).filter((o) => o.p.side === 'top' && !/^FID/i.test(o.p.ref) && expectedPads(o.p.footprint) !== 0);
  const md2 = maxPadDist * maxPadDist;
  const reset = () => {
    for (const q of pads) q.part = -1;
    for (const p of parts) p.pads = [];
  };
  const greedy = (cap, only) => {
    const pairs = [];
    for (let k = 0; k < pads.length; k++) {
      if (pads[k].part >= 0) continue;
      for (const o of top) {
        if (only && !only.has(o.i)) continue;
        const d = dist2(pads[k], o.p);
        if (d < md2) pairs.push([d, k, o.i]);
      }
    }
    pairs.sort((a, b) => a[0] - b[0]);
    for (const [, k, i] of pairs) {
      if (pads[k].part >= 0 || parts[i].pads.length >= cap[i]) continue;
      pads[k].part = i;
      parts[i].pads.push(k);
    }
  };
  // first pass: distance only
  const nameCap = parts.map((p) => expectedPads(p.footprint) ?? Infinity);
  greedy(nameCap);

  // learn patterns
  const rotate = (x, y, deg) => {
    const a = (deg * Math.PI) / 180, c = Math.cos(a), s = Math.sin(a);
    return [x * c - y * s, x * s + y * c];
  };
  const localOf = (p, sgn) => p.pads.map((k) => rotate(pads[k].x - p.x, pads[k].y - p.y, -sgn * (p.rot || 0)));
  const same = (a, b) => a.length === b.length && a.every((u) => b.some((v) => Math.abs(u[0] - v[0]) < TOL && Math.abs(u[1] - v[1]) < TOL));
  const groups = new Map();
  for (const o of top) {
    if (!o.p.footprint) continue;
    if (!groups.has(o.p.footprint)) groups.set(o.p.footprint, []);
    groups.get(o.p.footprint).push(o);
  }
  const learnt = new Map(); // footprint -> { tpl, sgn }
  for (const [fp, g] of groups) {
    if (g.length < 2) continue;
    let best = null;
    for (const sgn of [1, -1]) {
      for (const cand of g) {
        if (!cand.p.pads.length) continue;
        const tpl = localOf(cand.p, sgn);
        const agree = g.filter((o) => same(localOf(o.p, sgn), tpl)).length;
        if (!best || agree > best.agree) best = { tpl, sgn, agree };
      }
      if (best && best.agree === g.length) break;
    }
    if (best && best.agree >= 2 && best.agree >= Math.ceil(g.length * 0.5)) learnt.set(fp, best);
  }
  if (!learnt.size) return new Map();

  // second pass: pattern parts claim their pads, then distance for the rest
  reset();
  const claims = [];
  for (const o of top) {
    const L = learnt.get(o.p.footprint);
    if (!L) continue;
    for (const [lx, ly] of L.tpl) {
      const [dx, dy] = rotate(lx, ly, L.sgn * (o.p.rot || 0));
      const want = { x: o.p.x + dx, y: o.p.y + dy };
      let bk = -1, bd = TOL * TOL * 2;
      for (let k = 0; k < pads.length; k++) {
        const d = dist2(pads[k], want);
        if (d < bd) (bd = d), (bk = k);
      }
      if (bk >= 0) claims.push([bd, bk, o.i]);
    }
  }
  claims.sort((a, b) => a[0] - b[0]);
  for (const [, k, i] of claims) {
    if (pads[k].part >= 0) continue;
    pads[k].part = i;
    parts[i].pads.push(k);
  }
  const cap = parts.map((p, i) => (learnt.has(p.footprint) && top.some((o) => o.i === i) ? learnt.get(p.footprint).tpl.length : nameCap[i]));
  greedy(cap);
  const out = new Map();
  for (const [fp, L] of learnt) out.set(fp, L.tpl.length);
  return out;
}

function dist2(a, b) {
  const dx = a.x - b.x, dy = a.y - b.y;
  return dx * dx + dy * dy;
}

function buildDesign(files, overrides = {}, opts = {}) {
  const maxPadDist = opts.maxPadDist || 10;
  const warnings = [];
  const layers = [];
  let bomText = null, pnpText = null, bomFile = '', pnpFile = '';
  const ov = overrides.layers || {};
  for (const f of files) {
    let text;
    const isXlsx = /\.xlsx$/i.test(f.name);
    if (isXlsx) {
      try {
        text = xlsxToCsv(f.data);
      } catch (e) {
        warnings.push(`${f.name}: can't read this Excel file (${e.message}).`);
        text = '';
      }
    } else if (/\.xls$/i.test(f.name)) {
      warnings.push(`${f.name}: old Excel .xls files can't be read; save it as .xlsx or .csv.`);
      text = '';
    } else text = decodeText(f.data);
    let kind = ov[f.name] || '';
    if (!kind) {
      kind = isXlsx ? 'other' : layerKind(f.name, text.slice(0, 4000));
      if (kind === 'other' || kind === 'gerber') {
        const tk = /\.(csv|txt|pos|tsv|xlsx)$/i.test(f.name) ? tableKind(text) : '';
        if (tk) kind = tk;
      }
    }
    layers.push({ file: f.name, kind });
    if (kind === 'bom' && bomText != null) warnings.push(`Several BOM files: ${bomFile} is used, ${f.name} is ignored (one design = one board; set the other to "other" or delete it).`);
    else if (kind === 'pnp' && pnpText != null) warnings.push(`Several PnP files: ${pnpFile} is used, ${f.name} is ignored.`);
    if (kind === 'bom' && bomText == null) (bomText = text), (bomFile = f.name);
    else if (kind === 'pnp' && pnpText == null) (pnpText = text), (pnpFile = f.name);
    else if (/^(paste_top|outline|copper_top|mask_top)$/.test(kind)) layers[layers.length - 1].text = text;
  }
  const layerText = (k) => (layers.find((l) => l.kind === k && l.text) || {}).text;
  const g = {};
  for (const k of ['paste_top', 'outline', 'copper_top', 'mask_top']) {
    const t = layerText(k);
    if (t) g[k] = parseGerber(t);
  }
  for (const l of layers) delete l.text;

  // ---- outline and origin
  let box = null;
  let outlineSegs = [];
  if (g.outline && g.outline.draws.length) {
    const d = g.outline.draws;
    box = { x0: Infinity, y0: Infinity, x1: -Infinity, y1: -Infinity };
    for (const s of d) {
      box.x0 = Math.min(box.x0, s.x1, s.x2);
      box.x1 = Math.max(box.x1, s.x1, s.x2);
      box.y0 = Math.min(box.y0, s.y1, s.y2);
      box.y1 = Math.max(box.y1, s.y1, s.y2);
    }
    outlineSegs = d;
  } else if (g.outline && g.outline.regions.length) {
    box = g.outline.bbox;
    for (const r of g.outline.regions)
      for (let i = 0; i < r.pts.length; i++) {
        const a = r.pts[i], b = r.pts[(i + 1) % r.pts.length];
        outlineSegs.push({ x1: a[0], y1: a[1], x2: b[0], y2: b[1] });
      }
  } else {
    const src = g.paste_top || g.copper_top || g.mask_top;
    if (src && src.bbox) {
      box = src.bbox;
      warnings.push('No board outline layer: the board size is taken from the pads.');
    }
  }
  // ---- PnP (read here: without any Gerber the board box comes from the part positions)
  const pnp = pnpText != null ? readPnp(pnpText, overrides.pnpCols, overrides.pnpUnits) : null;
  if (!pnp) warnings.push('No pick & place (centroid) file: there are no parts.');
  else if (!pnp.rows.length) warnings.push('PnP file: no rows read (check the columns).');
  const noGerber = !box && !g.paste_top && !g.copper_top && !g.mask_top;
  if (!box && pnp && pnp.rows.some((r) => r.side === 'top')) {
    const top = pnp.rows.filter((r) => r.side === 'top');
    box = {
      x0: Math.min(...top.map((r) => r.x)) - 2,
      y0: Math.min(...top.map((r) => r.y)) - 2,
      x1: Math.max(...top.map((r) => r.x)) + 2,
      y1: Math.max(...top.map((r) => r.y)) + 2,
    };
    if (noGerber) warnings.push('No Gerber files: parts can be placed, but there is no paste and no board outline (board corner = 2 mm below / left of the parts). Use fiducials or "none" to find the board.');
  }
  if (!box) box = { x0: 0, y0: 0, x1: 0, y1: 0 };
  const ox = box.x0, oy = box.y0;
  const W = box.x1 - box.x0, H = box.y1 - box.y0;
  const r3 = (v) => Math.round(v * 1000) / 1000;

  // ---- pads (paste layer; without it the mask layer, then no paste is possible)
  const hasPaste = !!(g.paste_top && (g.paste_top.flashes.length || g.paste_top.regions.length));
  const padSrc = hasPaste ? g.paste_top : g.mask_top || g.copper_top;
  if (!hasPaste && !noGerber) warnings.push('No top paste layer: parts can be placed, but no paste dots are made.');
  const pads = [];
  if (padSrc) {
    for (const f of padSrc.flashes) pads.push({ x: r3(f.x - ox), y: r3(f.y - oy), w: r3(f.w), h: r3(f.h), area: f.area, part: -1 });
    for (const r of padSrc.regions) pads.push({ x: r3(r.x - ox), y: r3(r.y - oy), w: r3(r.w), h: r3(r.h), area: r.area, part: -1 });
  }

  // ---- BOM
  const bom = bomText != null ? readBom(bomText, overrides.bomCols) : null;
  if (!bom) warnings.push('No BOM file: part numbers are missing.');
  else if (bom.cols.pn < 0) warnings.push('BOM: no part number column found (choose it in the column list).');
  const bomByRef = new Map();
  if (bom) for (const row of bom.rows) for (const ref of row.refs) bomByRef.set(ref.toUpperCase(), row);

  // PnP coordinates: same origin as the Gerber, or already relative to the board corner? Take what fits the pads.
  const candidates = [
    { id: 'gerber', dx: -ox, dy: -oy },
    { id: 'board', dx: 0, dy: 0 },
  ];
  if (overrides.pnpOrigin) candidates.sort((a, b) => (a.id === overrides.pnpOrigin ? -1 : b.id === overrides.pnpOrigin ? 1 : 0));
  let align = candidates[0];
  if (pnp && pads.length && !overrides.pnpOrigin) {
    let best = -1;
    for (const c of candidates) {
      let hit = 0;
      for (const r of pnp.rows) {
        if (r.side !== 'top') continue;
        const p = { x: r.x + c.dx, y: r.y + c.dy };
        for (const pad of pads)
          if (dist2(p, pad) < 9) {
            hit++;
            break;
          }
      }
      if (hit > best) (best = hit), (align = c);
    }
  }

  const parts = [];
  const seen = new Set();
  if (pnp)
    for (const r of pnp.rows) {
      const key = r.ref.toUpperCase();
      if (seen.has(key)) {
        warnings.push(`PnP: ${r.ref} appears twice, the second row is ignored.`);
        continue;
      }
      seen.add(key);
      const b = bomByRef.get(key);
      parts.push({
        ref: r.ref,
        value: (b && b.value) || r.value,
        footprint: (b && b.footprint) || r.footprint,
        pn: b ? b.pn : '',
        x: r3(r.x + align.dx),
        y: r3(r.y + align.dy),
        rot: r.rot,
        side: r.side,
        pads: [],
        warnings: [],
        inBom: !!b,
      });
    }
  if (bom) {
    const missing = [];
    for (const ref of bomByRef.keys()) if (!seen.has(ref)) missing.push(ref);
    if (missing.length) warnings.push(`In the BOM but not in the PnP file: ${missing.slice(0, 12).join(', ')}${missing.length > 12 ? ' ...' : ''}`);
  }

  const templates = assignPads(parts, pads, maxPadDist);

  // ---- checks per part
  const byFootprint = new Map();
  for (const p of parts) {
    if (p.side !== 'top') continue;
    const key = p.footprint || p.pn;
    if (!key) continue;
    if (!byFootprint.has(key)) byFootprint.set(key, []);
    byFootprint.get(key).push(p.pads.length);
  }
  const mode = (arr) => {
    const c = new Map();
    for (const v of arr) c.set(v, (c.get(v) || 0) + 1);
    let best = null, n = 0;
    for (const [v, k] of c) if (k > n) (n = k), (best = v);
    return { v: best, n, total: arr.length };
  };
  for (const p of parts) {
    if (p.side !== 'top') p.warnings.push('bottom side');
    if (!p.inBom) p.warnings.push('not in the BOM');
    else if (!p.pn) p.warnings.push('no part number');
    if (p.side === 'top' && !noGerber) {
      if (expectedPads(p.footprint) === 0) p.warnings.push('through-hole part (not placed)');
      else if (!p.pads.length) p.warnings.push('no pads found');
      else {
        let exp = templates.has(p.footprint) ? templates.get(p.footprint) : expectedPads(p.footprint);
        const grp = byFootprint.get(p.footprint || p.pn);
        if (exp == null && grp && grp.length >= 3) {
          const m = mode(grp);
          if (m.n >= Math.ceil(m.total * 0.6)) exp = m.v;
        }
        p.expected = exp;
        if (exp != null && p.pads.length !== exp) p.warnings.push(`${p.pads.length} pads, expected ${exp}`);
      }
    }
    // Fiducials are not placed
    p.isFiducial = /^FID/i.test(p.ref);
    p.defaultOn = p.side === 'top' && !!p.pn && (p.pads.length > 0 || noGerber) && expectedPads(p.footprint) !== 0 && !p.isFiducial &&!p.warnings.some((w) => /pads, expected/.test(w));
  }

  // ---- fiducial candidates: FID* parts, isolated round copper flashes without paste
  const fiducials = [];
  for (const p of parts) if (p.isFiducial && p.side === 'top') fiducials.push({ x: p.x, y: p.y, d: 1, ref: p.ref });
  const cu = g.copper_top || g.mask_top;
  if (cu) {
    const round = cu.flashes.filter((f) => f.shape === 'circle' && f.w >= 0.5 && f.w <= 1.6);
    const allCu = cu.flashes;
    for (const f of round) {
      const q = { x: f.x - ox, y: f.y - oy };
      if (fiducials.some((o) => dist2(o, q) < 1)) continue;
      if (pads.some((pd) => dist2(pd, q) < 0.25)) continue; // pasted pad
      if (allCu.some((o) => o !== f && dist2({ x: o.x - ox, y: o.y - oy }, q) < 9)) continue; // not isolated (3 mm)
      if (parts.some((p) => p.side === 'top' && !p.isFiducial && dist2(p, q) < 4)) continue; // part pad
      if (parts.some((p) => expectedPads(p.footprint) === 0 && dist2(p, q) < 64)) continue; // through-hole part's pin
      fiducials.push({ x: r3(q.x), y: r3(q.y), d: r3(f.w) });
    }
  }

  // ---- drawing: outline segments, copper flashes (faint)
  const seg = outlineSegs.map((s) => [r3(s.x1 - ox), r3(s.y1 - oy), r3(s.x2 - ox), r3(s.y2 - oy)]);
  const copper = [];
  if (g.copper_top) for (const f of g.copper_top.flashes.slice(0, 5000)) copper.push([r3(f.x - ox), r3(f.y - oy), r3(f.w), r3(f.h)]);

  return {
    width: r3(W),
    height: r3(H),
    hasPaste,
    align: align.id,
    layers,
    bom: bom ? { file: bomFile, header: bom.header, cols: bom.cols } : null,
    pnp: pnp ? { file: pnpFile, header: pnp.header, cols: pnp.cols, units: pnp.units } : null,
    pads,
    parts,
    fiducials,
    outline: seg,
    copper,
    warnings,
  };
}

module.exports = { buildDesign, expectedPads };
