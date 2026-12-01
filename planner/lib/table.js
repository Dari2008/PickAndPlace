'use strict';
// BOM and pick & place (centroid) files: CSV / TSV / KiCad .pos, column detection.
//   decodeText(buffer)              UTF-8 or UTF-16 (EasyEDA writes UTF-16 TSV)
//   readTable(text)                 { header: [...], rows: [[...]] }
//   readBom(text, cols?)            { cols, rows: [{ refs:[...], value, footprint, pn }] }
//   readPnp(text, cols?)            { cols, units, rows: [{ ref, value, footprint, x, y, rot, side }] }
//   expandRefs("R1-R4, C5")         ['R1','R2','R3','R4','C5']
// `cols` maps a field to a column index, to override the detection.

function decodeText(buf) {
  if (typeof buf === 'string') return buf;
  if (buf[0] === 0xff && buf[1] === 0xfe) return buf.subarray(2).toString('utf16le');
  if (buf[0] === 0xfe && buf[1] === 0xff) {
    const sw = Buffer.from(buf.subarray(2));
    sw.swap16();
    return sw.toString('utf16le');
  }
  // UTF-16 without BOM: every second byte 0
  if (buf.length > 4 && buf[1] === 0 && buf[3] === 0) return buf.toString('utf16le');
  let s = buf.toString('utf8');
  if (s.charCodeAt(0) === 0xfeff) s = s.slice(1);
  return s;
}

function splitLine(line, delim) {
  if (delim === 'ws') return line.trim().split(/\s+/);
  const out = [];
  let cur = '', q = false;
  for (let i = 0; i < line.length; i++) {
    const c = line[i];
    if (q) {
      if (c === '"') {
        if (line[i + 1] === '"') {
          cur += '"';
          i++;
        } else q = false;
      } else cur += c;
    } else if (c === '"') q = true;
    else if (c === delim) {
      out.push(cur.trim());
      cur = '';
    } else cur += c;
  }
  out.push(cur.trim());
  return out;
}

function readTable(text) {
  const lines = text.replace(/\r\n?/g, '\n').split('\n');
  // KiCad ASCII .pos: "# Ref Val Package PosX PosY Rot Side" header, whitespace columns
  const posHead = lines.findIndex((l) => /^#\s*Ref\s+Val/i.test(l));
  if (posHead >= 0) {
    const header = lines[posHead].replace(/^#\s*/, '').trim().split(/\s+/);
    const rows = [];
    for (const l of lines.slice(posHead + 1)) {
      if (!l.trim() || l.trim().startsWith('#')) continue;
      rows.push(splitLine(l, 'ws'));
    }
    const unit = /##\s*Unit\s*=\s*(\w+)/i.exec(text);
    return { header, rows, unitHint: unit ? unit[1].toLowerCase() : '' };
  }
  const body = lines.filter((l) => l.trim() !== '');
  if (!body.length) return { header: [], rows: [] };
  // Header = first line that has the most delimiters; delimiter = the most common of , ; \t
  const counts = { ',': 0, ';': 0, '\t': 0 };
  for (const d of Object.keys(counts)) counts[d] = splitLine(body[0], d).length;
  const delim = Object.keys(counts).sort((a, b) => counts[b] - counts[a])[0];
  // Skip title lines (fewer columns) before the header
  let h = 0;
  const width = (l) => splitLine(l, delim).length;
  const maxW = Math.max(...body.slice(0, 10).map(width));
  while (h < body.length - 1 && width(body[h]) < maxW) h++;
  const header = splitLine(body[h], delim);
  const rows = body.slice(h + 1).map((l) => splitLine(l, delim));
  return { header, rows, unitHint: '' };
}

const BOM_COLS = {
  refs: [/^(designators?|references?|refs?|ref ?des|part ?references?|parts)$/i, /designator|reference/i],
  value: [/^(comment|value|val|name|description)$/i, /comment|value/i],
  footprint: [/^(footprint|package|pattern|case)$/i, /footprint|package/i],
  // LCSC / supplier numbers first (that's what the feeders carry), manufacturer part numbers only without them
  pn: [
    /^(lcsc|lcsc ?part ?#?|lcsc ?part ?number|jlcpcb ?part ?#?|jlc ?part|supplier ?part( ?number)?)$/i,
    /lcsc|jlc|supplier ?part/i,
    /^(part ?id|mpn|manufacturer ?part( ?number)?|part ?number|pn)$/i,
    /mpn|manufacturer ?part|part.?n/i,
  ],
};
const PNP_COLS = {
  ref: [/^(designator|ref|reference|refdes|part)$/i, /designator|^ref/i],
  value: [/^(val|value)$/i, /^(comment|device|name)$/i, /value|comment/i],
  footprint: [/^(package|footprint)$/i, /package|footprint/i],
  x: [/^(mid ?x|posx|pos ?x|center ?x|centre ?x|x)$/i, /mid.?x|pos.?x|cent.*x|^x/i],
  y: [/^(mid ?y|posy|pos ?y|center ?y|centre ?y|y)$/i, /mid.?y|pos.?y|cent.*y|^y/i],
  rot: [/^(rotation|rot|angle)$/i, /rot|angle/i],
  side: [/^(layer|side|tb|top ?\/ ?bottom)$/i, /layer|side/i],
};

function detect(header, spec, overrides) {
  const cols = {};
  const used = new Set();
  for (const [field, pats] of Object.entries(spec)) {
    if (overrides && overrides[field] != null && overrides[field] !== '') {
      cols[field] = +overrides[field];
      used.add(cols[field]);
      continue;
    }
    let idx = -1;
    for (const p of pats) {
      idx = header.findIndex((h, i) => !used.has(i) && p.test(h.trim()));
      if (idx >= 0) break;
    }
    cols[field] = idx;
    if (idx >= 0) used.add(idx);
  }
  return cols;
}

function expandRefs(s) {
  const out = [];
  for (const tok of String(s || '').split(/[\s,;]+/)) {
    if (!tok) continue;
    const m = /^([A-Za-z_]+)(\d+)\s*-\s*(?:\1)?(\d+)$/.exec(tok);
    if (m && +m[3] >= +m[2] && +m[3] - +m[2] < 1000) for (let n = +m[2]; n <= +m[3]; n++) out.push(m[1] + n);
    else out.push(tok);
  }
  return out;
}

function readBom(text, overrides) {
  const t = readTable(text);
  const cols = detect(t.header, BOM_COLS, overrides);
  const rows = [];
  for (const r of t.rows) {
    if (cols.refs < 0) break;
    const refs = expandRefs(r[cols.refs]);
    if (!refs.length) continue;
    rows.push({
      refs,
      value: cols.value >= 0 ? r[cols.value] || '' : '',
      footprint: cols.footprint >= 0 ? r[cols.footprint] || '' : '',
      pn: cols.pn >= 0 ? (r[cols.pn] || '').trim() : '',
    });
  }
  return { header: t.header, cols, rows };
}

function numUnit(s) {
  const m = /^\s*([-+]?\d*\.?\d+(?:e[-+]?\d+)?)\s*(mm|mil|in)?\s*$/i.exec(String(s || ''));
  if (!m) return null;
  return { v: parseFloat(m[1]), unit: (m[2] || '').toLowerCase() };
}

function readPnp(text, overrides, unitOverride) {
  const t = readTable(text);
  const cols = detect(t.header, PNP_COLS, overrides);
  const rows = [];
  let unit = unitOverride || t.unitHint || '';
  if (!unit) {
    const hdr = t.header.join(' ').toLowerCase();
    if (/\(mil\)|\bmil\b/.test(hdr)) unit = 'mil';
    else if (/\(mm\)|\bmm\b/.test(hdr)) unit = 'mm';
  }
  for (const r of t.rows) {
    if (cols.ref < 0 || cols.x < 0 || cols.y < 0) break;
    const ref = (r[cols.ref] || '').trim();
    const x = numUnit(r[cols.x]), y = numUnit(r[cols.y]);
    if (!ref || !x || !y) continue;
    if (!unit && x.unit) unit = x.unit;
    const kOf = (u) => ((u || unit) === 'mil' ? 0.0254 : (u || unit) === 'in' ? 25.4 : 1);
    const rot = cols.rot >= 0 ? numUnit(r[cols.rot]) : null;
    const sideRaw = cols.side >= 0 ? (r[cols.side] || '').toLowerCase() : 'top';
    rows.push({
      ref,
      value: cols.value >= 0 ? r[cols.value] || '' : '',
      footprint: cols.footprint >= 0 ? r[cols.footprint] || '' : '',
      x: x.v * kOf(x.unit),
      y: y.v * kOf(y.unit),
      rot: rot ? rot.v : 0,
      side: /^(b|bot|bottom|back)/.test(sideRaw) ? 'bottom' : 'top',
    });
  }
  return { header: t.header, cols, units: unit || 'mm', rows };
}

// Is this text a BOM or a PnP file? 'bom' | 'pnp' | ''
function tableKind(text) {
  const t = readTable(text);
  if (!t.header.length) return '';
  const p = detect(t.header, PNP_COLS);
  if (p.ref >= 0 && p.x >= 0 && p.y >= 0) return 'pnp';
  const b = detect(t.header, BOM_COLS);
  if (b.refs >= 0) return 'bom';
  return '';
}

module.exports = { decodeText, readTable, readBom, readPnp, expandRefs, tableKind, BOM_COLS, PNP_COLS };
