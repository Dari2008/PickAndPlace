'use strict';
// Excel .xlsx (Office Open XML) -> CSV text of its first worksheet, for BOM and PnP files.
//   xlsxToCsv(buffer) -> 'a,b\n"c,d",e\n'
// Reads shared strings, inline strings, numbers and booleans; formulas give their cached value.
const { unzip } = require('./zip');

function xmlText(s) {
  return s
    .replace(/<[^>]+>/g, '')
    .replace(/&#x([0-9a-f]+);/gi, (_, h) => String.fromCodePoint(parseInt(h, 16)))
    .replace(/&#(\d+);/g, (_, d) => String.fromCodePoint(+d))
    .replace(/&lt;/g, '<')
    .replace(/&gt;/g, '>')
    .replace(/&quot;/g, '"')
    .replace(/&apos;/g, "'")
    .replace(/&amp;/g, '&');
}

// Text of all <t> elements inside s (rich text runs are joined; phonetic <rPh> runs are left out)
function tText(s) {
  s = s.replace(/<rPh\b[\s\S]*?<\/rPh>/g, '');
  let out = '';
  const re = /<t(?:\s[^>]*)?>([\s\S]*?)<\/t>/g;
  let m;
  while ((m = re.exec(s))) out += xmlText(m[1]);
  return out;
}

function colIndex(ref) {
  const m = /^([A-Z]+)/.exec(ref || '');
  if (!m) return -1;
  let n = 0;
  for (const c of m[1]) n = n * 26 + (c.charCodeAt(0) - 64);
  return n - 1;
}

function csvCell(v) {
  return /[",\r\n]/.test(v) ? `"${v.replace(/"/g, '""')}"` : v;
}

function xlsxToCsv(buf) {
  const entries = unzip(buf);
  const get = (name) => {
    const e = entries.find((x) => x.name.replace(/^\/+/, '').toLowerCase() === name.toLowerCase());
    return e ? e.data.toString('utf8') : null;
  };
  // First sheet in workbook order (workbook.xml + its relationships), else sheet1.xml
  let sheetPath = 'xl/worksheets/sheet1.xml';
  const wb = get('xl/workbook.xml');
  const rels = get('xl/_rels/workbook.xml.rels');
  if (wb && rels) {
    const first = /<sheet\b[^>]*\br:id="([^"]+)"/.exec(wb);
    if (first) {
      const rel = new RegExp(`<Relationship\\b[^>]*\\bId="${first[1]}"[^>]*>`).exec(rels);
      const target = rel && /Target="([^"]+)"/.exec(rel[0]);
      if (target) sheetPath = target[1].startsWith('/') ? target[1].slice(1) : 'xl/' + target[1].replace(/^\.\//, '');
    }
  }
  const sheet = get(sheetPath) || get('xl/worksheets/sheet1.xml');
  if (!sheet) throw new Error('xlsx: no worksheet found');
  const shared = [];
  const sst = get('xl/sharedStrings.xml');
  if (sst) {
    const re = /<si>([\s\S]*?)<\/si>|<si\/>/g;
    let m;
    while ((m = re.exec(sst))) shared.push(m[1] ? tText(m[1]) : '');
  }
  const rows = [];
  const rowRe = /<row\b[^>]*?(?:\/>|>([\s\S]*?)<\/row>)/g;
  let rm;
  while ((rm = rowRe.exec(sheet))) {
    const cells = [];
    const cellRe = /<c\b([^>]*?)(?:\/>|>([\s\S]*?)<\/c>)/g;
    let cm, next = 0;
    while ((cm = cellRe.exec(rm[1] || ''))) {
      const attrs = cm[1], body = cm[2] || '';
      const r = /\br="([A-Z]+\d+)"/.exec(attrs);
      const col = r ? colIndex(r[1]) : next;
      next = col + 1;
      const type = (/\bt="(\w+)"/.exec(attrs) || [])[1] || 'n';
      const v = /<v>([\s\S]*?)<\/v>/.exec(body);
      let val = '';
      if (type === 's') val = v ? shared[+v[1]] || '' : '';
      else if (type === 'inlineStr') val = tText(body);
      else if (type === 'b') val = v && v[1] === '1' ? 'TRUE' : 'FALSE';
      else val = v ? xmlText(v[1]) : '';
      cells[col] = val;
    }
    rows.push(Array.from(cells, (c) => c ?? ''));
  }
  while (rows.length && rows[rows.length - 1].every((c) => !c)) rows.pop();
  return rows.map((r) => r.map((c) => csvCell(String(c).trim())).join(',')).join('\n') + '\n';
}

module.exports = { xlsxToCsv };
