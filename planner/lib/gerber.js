'use strict';
// RS-274X (extended Gerber) reader, enough for pad and outline layers:
//   parseGerber(text) -> { units, flashes: [{x, y, w, h, area, shape, d}], regions: [{x, y, w, h, area, pts}],
//                          draws: [{x1, y1, x2, y2, w}], bbox }
// Coordinates are always mm. Flash sizes come from the aperture (C, R, O, P and macros with
// primitives 1 circle, 4 outline, 5 polygon, 20/21 lines; others only widen the box).
// Not handled (rare in pad layers): step & repeat (%SR), %LP clear (treated as dark), mirroring.

function evalExpr(expr, vars) {
  // Gerber macro arithmetic: + - x X / and parentheses, $n variables
  const src = expr.replace(/\$(\d+)/g, (_, n) => `(${vars[+n] ?? 0})`).replace(/[xX]/g, '*');
  if (!/^[-+*/().\d\s eE]*$/.test(src)) return 0;
  try {
    // eslint-disable-next-line no-new-func
    const v = Function(`"use strict";return (${src});`)();
    return Number.isFinite(v) ? v : 0;
  } catch {
    return 0;
  }
}

function rotPt(x, y, deg) {
  if (!deg) return [x, y];
  const a = (deg * Math.PI) / 180, c = Math.cos(a), s = Math.sin(a);
  return [x * c - y * s, x * s + y * c];
}

function polyArea(pts) {
  let a = 0;
  for (let i = 0, j = pts.length - 1; i < pts.length; j = i++) a += (pts[j][0] + pts[i][0]) * (pts[j][1] - pts[i][1]);
  return Math.abs(a / 2);
}

function boxOf(pts) {
  let x0 = Infinity, y0 = Infinity, x1 = -Infinity, y1 = -Infinity;
  for (const [x, y] of pts) {
    if (x < x0) x0 = x;
    if (x > x1) x1 = x;
    if (y < y0) y0 = y;
    if (y > y1) y1 = y;
  }
  return { x0, y0, x1, y1 };
}

// Shape of a macro aperture: points (for the box) and area (sum of dark primitives, overlaps counted twice)
function macroShape(body, params) {
  const vars = [0, ...params];
  const pts = [];
  let area = 0;
  for (let stmt of body) {
    stmt = stmt.trim();
    if (!stmt || /^0(s|$)/.test(stmt)) continue;
    const asg = /^\$(\d+)\s*=(.*)$/.exec(stmt);
    if (asg) {
      vars[+asg[1]] = evalExpr(asg[2], vars);
      continue;
    }
    const f = stmt.split(',').map((s) => evalExpr(s, vars));
    const code = f[0];
    if (code === 0) continue;
    if (code === 1) {
      // circle: exposure, diameter, cx, cy, [rot]
      const [, exp, d, cx, cy, rot = 0] = f;
      const [x, y] = rotPt(cx, cy, rot);
      pts.push([x - d / 2, y - d / 2], [x + d / 2, y + d / 2]);
      if (exp) area += (Math.PI * d * d) / 4;
    } else if (code === 20 || code === 2) {
      // vector line: exposure, width, x1, y1, x2, y2, rot
      const [, exp, w, x1, y1, x2, y2, rot = 0] = f;
      const len = Math.hypot(x2 - x1, y2 - y1) || 0;
      const nx = len ? (-(y2 - y1) / len) * (w / 2) : 0, ny = len ? ((x2 - x1) / len) * (w / 2) : 0;
      for (const p of [[x1 + nx, y1 + ny], [x1 - nx, y1 - ny], [x2 + nx, y2 + ny], [x2 - nx, y2 - ny]]) pts.push(rotPt(p[0], p[1], rot));
      if (exp) area += len * w;
    } else if (code === 21) {
      // centre line: exposure, width, height, cx, cy, rot
      const [, exp, w, h, cx, cy, rot = 0] = f;
      for (const p of [[cx - w / 2, cy - h / 2], [cx + w / 2, cy - h / 2], [cx + w / 2, cy + h / 2], [cx - w / 2, cy + h / 2]])
        pts.push(rotPt(p[0], p[1], rot));
      if (exp) area += w * h;
    } else if (code === 22) {
      // lower-left line (old): exposure, w, h, x, y, rot
      const [, exp, w, h, x, y, rot = 0] = f;
      for (const p of [[x, y], [x + w, y], [x + w, y + h], [x, y + h]]) pts.push(rotPt(p[0], p[1], rot));
      if (exp) area += w * h;
    } else if (code === 4) {
      // outline: exposure, n, x0, y0, ... xn, yn, rot
      const exp = f[1], n = f[2];
      const rot = f[3 + 2 * (n + 1)] || 0;
      const poly = [];
      for (let i = 0; i <= n; i++) poly.push(rotPt(f[3 + 2 * i], f[4 + 2 * i], rot));
      pts.push(...poly);
      if (exp) area += polyArea(poly);
    } else if (code === 5) {
      // polygon: exposure, vertices, cx, cy, diameter, rot
      const [, exp, n, cx, cy, d, rot = 0] = f;
      const poly = [];
      for (let i = 0; i < n; i++) {
        const a = rot + (360 * i) / n;
        poly.push(rotPt(cx + (d / 2) * Math.cos((a * Math.PI) / 180), cy + (d / 2) * Math.sin((a * Math.PI) / 180), 0));
      }
      pts.push(...poly);
      if (exp) area += polyArea(poly);
    } else if (code === 7) {
      // thermal: cx, cy, outer, inner, gap, rot
      const [, cx, cy, od] = f;
      pts.push([cx - od / 2, cy - od / 2], [cx + od / 2, cy + od / 2]);
      area += (Math.PI * od * od) / 4 * 0.6;
    }
  }
  if (!pts.length) return { w: 0, h: 0, area: 0, cx: 0, cy: 0 };
  const b = boxOf(pts);
  const w = b.x1 - b.x0, h = b.y1 - b.y0;
  return { w, h, area: Math.min(area, w * h), cx: (b.x0 + b.x1) / 2, cy: (b.y0 + b.y1) / 2 };
}

function apertureShape(ap, macros, scale) {
  const sh = apertureShapeRaw(ap, macros);
  return { ...sh, w: sh.w * scale, h: sh.h * scale, cx: sh.cx * scale, cy: sh.cy * scale, area: sh.area * scale * scale };
}

function apertureShapeRaw(ap, macros) {
  const p = ap.params;
  switch (ap.type) {
    case 'C':
      return { w: p[0] || 0, h: p[0] || 0, area: (Math.PI * (p[0] || 0) ** 2) / 4, shape: 'circle', cx: 0, cy: 0 };
    case 'R':
      return { w: p[0] || 0, h: p[1] ?? p[0] ?? 0, area: (p[0] || 0) * (p[1] ?? p[0] ?? 0), shape: 'rect', cx: 0, cy: 0 };
    case 'O': {
      const w = p[0] || 0, h = p[1] ?? w;
      const r = Math.min(w, h) / 2;
      return { w, h, area: w * h - (4 - Math.PI) * r * r, shape: 'oval', cx: 0, cy: 0 };
    }
    case 'P': {
      const d = p[0] || 0;
      const n = p[1] || 4;
      return { w: d, h: d, area: 0.5 * n * (d / 2) ** 2 * Math.sin((2 * Math.PI) / n), shape: 'poly', cx: 0, cy: 0 };
    }
    default: {
      const m = macros[ap.type];
      if (!m) return { w: 0, h: 0, area: 0, shape: 'unknown', cx: 0, cy: 0 };
      return { ...macroShape(m, p), shape: 'macro' };
    }
  }
}

function parseGerber(text) {
  const out = { units: 'mm', flashes: [], regions: [], draws: [], fileFunction: '' };
  let fmt = { xi: 2, xd: 4, yi: 2, yd: 4, trail: false };
  let scale = 1; // to mm
  const apertures = {};
  const macros = {};
  let cur = null;
  let x = 0, y = 0;
  let interp = 1; // 1 linear, 2 cw, 3 ccw
  let region = null; // array of contours while G36
  let contour = null;

  const num = (s, ints, decs) => {
    if (s == null) return null;
    if (s.includes('.')) return parseFloat(s) * scale;
    let neg = false;
    if (s[0] === '-' || s[0] === '+') {
      neg = s[0] === '-';
      s = s.slice(1);
    }
    if (fmt.trail) s = s.padEnd(ints + decs, '0');
    const v = parseInt(s, 10) / 10 ** decs;
    return (neg ? -v : v) * scale;
  };

  // Split into extended commands (%...%) and word commands (...*)
  const tokens = [];
  let i = 0;
  while (i < text.length) {
    const c = text[i];
    if (c === '%') {
      const j = text.indexOf('%', i + 1);
      if (j < 0) break;
      tokens.push({ ext: true, s: text.slice(i + 1, j) });
      i = j + 1;
    } else if (c === '\r' || c === '\n' || c === ' ' || c === '\t') i++;
    else {
      const j = text.indexOf('*', i);
      if (j < 0) break;
      tokens.push({ ext: false, s: text.slice(i, j).replace(/\s+/g, '') });
      i = j + 1;
    }
  }

  const arcPoints = (x1, y1, x2, y2, ci, cj, dir) => {
    const cx = x1 + ci, cy = y1 + cj;
    const r = Math.hypot(x1 - cx, y1 - cy);
    let a1 = Math.atan2(y1 - cy, x1 - cx), a2 = Math.atan2(y2 - cy, x2 - cx);
    if (dir === 3) {
      if (a2 <= a1) a2 += 2 * Math.PI;
    } else if (a2 >= a1) a2 -= 2 * Math.PI;
    if (Math.abs(x1 - x2) < 1e-9 && Math.abs(y1 - y2) < 1e-9) a2 = a1 + (dir === 3 ? 2 : -2) * Math.PI;
    const n = Math.max(4, Math.ceil((Math.abs(a2 - a1) * r) / 0.2));
    const pts = [];
    for (let k = 1; k <= n; k++) {
      const a = a1 + ((a2 - a1) * k) / n;
      pts.push([cx + r * Math.cos(a), cy + r * Math.sin(a)]);
    }
    return pts;
  };

  for (const t of tokens) {
    if (t.ext) {
      const parts = t.s.split('*').filter((s) => s.trim() !== '');
      if (!parts.length) continue;
      const head = parts[0].trim();
      if (head.startsWith('FS')) {
        const m = /FS([LT])?([AI])?X(\d)(\d)Y(\d)(\d)/.exec(head);
        if (m) fmt = { trail: m[1] === 'T', xi: +m[3], xd: +m[4], yi: +m[5], yd: +m[6] };
      } else if (head.startsWith('MO')) {
        out.units = head.includes('IN') ? 'in' : 'mm';
        scale = out.units === 'in' ? 25.4 : 1;
      } else if (head.startsWith('AM')) {
        macros[head.slice(2)] = parts.slice(1).map((s) => s.replace(/\s+/g, ''));
      } else if (head.startsWith('AD')) {
        for (const p of parts) {
          const m = /^ADD(\d+)([A-Za-z_.$][\w.$-]*)(?:,(.*))?$/.exec(p.trim());
          if (!m) continue;
          const params = m[3] ? m[3].split('X').map((v) => parseFloat(v)) : [];
          apertures[m[1]] = { type: m[2], params };
        }
      } else if (head.startsWith('TF.FileFunction') || head.startsWith('TF.FileFunction,')) {
        out.fileFunction = head.slice(16);
      }
      continue;
    }
    let s = t.s;
    if (!s || s.startsWith('G04')) continue;
    if (s === 'M02' || s === 'M00' || s === 'M30') break;
    // Inline aperture select (G54D10) or plain D10
    const dsel = /^(?:G54)?D(\d+)$/.exec(s);
    if (dsel && +dsel[1] >= 10) {
      cur = dsel[1];
      continue;
    }
    if (s === 'G36') {
      region = [];
      contour = null;
      continue;
    }
    if (s === 'G37') {
      if (contour && contour.length > 2) region.push(contour);
      for (const c of region || []) {
        const b = boxOf(c);
        const area = polyArea(c);
        if (area <= 0) continue;
        let cx = 0, cy = 0, a2 = 0;
        for (let k = 0, j = c.length - 1; k < c.length; j = k++) {
          const f = c[j][0] * c[k][1] - c[k][0] * c[j][1];
          a2 += f;
          cx += (c[j][0] + c[k][0]) * f;
          cy += (c[j][1] + c[k][1]) * f;
        }
        const ok = Math.abs(a2) > 1e-12;
        out.regions.push({
          x: ok ? cx / (3 * a2) : (b.x0 + b.x1) / 2,
          y: ok ? cy / (3 * a2) : (b.y0 + b.y1) / 2,
          w: b.x1 - b.x0,
          h: b.y1 - b.y0,
          area,
          pts: c,
        });
      }
      region = null;
      contour = null;
      continue;
    }
    if (s === 'G74' || s === 'G75' || s === 'G70' || s === 'G71' || s === 'G90' || s === 'G91') {
      if (s === 'G70') scale = 25.4;
      if (s === 'G71') scale = 1;
      continue;
    }
    const g = /^G0?([123])(?=[XYIJD]|$)/.exec(s);
    if (g) {
      interp = +g[1];
      s = s.slice(g[0].length);
      if (!s) continue;
    }
    const m = /^(?:X([+-]?[\d.]+))?(?:Y([+-]?[\d.]+))?(?:I([+-]?[\d.]+))?(?:J([+-]?[\d.]+))?(?:D0?([123]))?$/.exec(s);
    if (!m) continue;
    const nx = m[1] != null ? num(m[1], fmt.xi, fmt.xd) : x;
    const ny = m[2] != null ? num(m[2], fmt.yi, fmt.yd) : y;
    const ci = m[3] != null ? num(m[3], fmt.xi, fmt.xd) : 0;
    const cj = m[4] != null ? num(m[4], fmt.yi, fmt.yd) : 0;
    const d = m[5] ? +m[5] : 1;
    if (region) {
      if (d === 2) {
        if (contour && contour.length > 2) region.push(contour);
        contour = [[nx, ny]];
      } else if (d === 1) {
        if (!contour) contour = [[x, y]];
        if (interp === 1) contour.push([nx, ny]);
        else contour.push(...arcPoints(x, y, nx, ny, ci, cj, interp));
      }
    } else if (d === 3) {
      const ap = apertures[cur];
      if (ap) {
        const sh = apertureShape(ap, macros, scale);
        out.flashes.push({ x: nx + sh.cx, y: ny + sh.cy, w: sh.w, h: sh.h, area: sh.area, shape: sh.shape, d: cur });
      }
    } else if (d === 1) {
      const ap = apertures[cur];
      const w = ap && ap.type === 'C' ? (ap.params[0] || 0) * scale : 0;
      if (interp === 1) out.draws.push({ x1: x, y1: y, x2: nx, y2: ny, w });
      else {
        let px = x, py = y;
        for (const [qx, qy] of arcPoints(x, y, nx, ny, ci, cj, interp)) {
          out.draws.push({ x1: px, y1: py, x2: qx, y2: qy, w });
          px = qx;
          py = qy;
        }
      }
    }
    x = nx;
    y = ny;
  }
  const all = [];
  for (const f of out.flashes) all.push([f.x - f.w / 2, f.y - f.h / 2], [f.x + f.w / 2, f.y + f.h / 2]);
  for (const r of out.regions) all.push([r.x - r.w / 2, r.y - r.h / 2], [r.x + r.w / 2, r.y + r.h / 2]);
  for (const d of out.draws) all.push([d.x1, d.y1], [d.x2, d.y2]);
  out.bbox = all.length ? boxOf(all) : null;
  return out;
}

// Which layer a Gerber file is, from its name or %TF.FileFunction
function layerKind(name, text) {
  const n = name.toLowerCase();
  const ff = /%TF\.FileFunction,([^*%]*)/.exec(text || '');
  if (ff) {
    const f = ff[1].toLowerCase();
    if (f.startsWith('paste,top')) return 'paste_top';
    if (f.startsWith('paste,bot')) return 'paste_bottom';
    if (f.startsWith('profile')) return 'outline';
    if (f.startsWith('copper') && f.includes('top')) return 'copper_top';
    if (f.startsWith('copper') && f.includes('bot')) return 'copper_bottom';
    if (f.startsWith('soldermask,top')) return 'mask_top';
    if (f.startsWith('legend,top')) return 'silk_top';
  }
  if (/\.(drl|xln|txt|json|pdf|csv|pos|rpt|gbrjob)$/.test(n)) return 'other';
  if (/(f[._]paste|toppaste|top[_ ]?paste|pastetop|paste_top|\.gtp$|\.crc$|\.tsp$)/.test(n)) return 'paste_top';
  if (/(b[._]paste|bottompaste|bottom[_ ]?paste|\.gbp$)/.test(n)) return 'paste_bottom';
  if (/(edge[._]cuts|boardoutline|outline|\.gko$|\.gm1$|\.gml$|profile)/.test(n)) return 'outline';
  if (/(f[._]cu|toplayer|top[_ ]?copper|\.gtl$|\.cmp$)/.test(n)) return 'copper_top';
  if (/(b[._]cu|bottomlayer|\.gbl$)/.test(n)) return 'copper_bottom';
  if (/(f[._]mask|topsoldermask|top[_ ]?mask|\.gts$)/.test(n)) return 'mask_top';
  if (/(f[._]silk|topsilk|\.gto$)/.test(n)) return 'silk_top';
  if (/(b[._]mask|bottomsoldermask|\.gbs$|b[._]silk|bottomsilk|\.gbo$|drill|document|\.gdd$|\.gdl$|fab|courtyard)/.test(n)) return 'other';
  if (/\.(gbr|ger|g[a-z0-9]{1,2}|art|pho)$/.test(n)) return 'gerber';
  return 'other';
}

module.exports = { parseGerber, layerKind, evalExpr, macroShape, polyArea };
