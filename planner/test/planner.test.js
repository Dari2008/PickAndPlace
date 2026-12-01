'use strict';
const test = require('node:test');
const assert = require('node:assert');
const zlib = require('node:zlib');
const { parseGerber, layerKind, evalExpr } = require('../lib/gerber');
const { readBom, readPnp, expandRefs, decodeText, tableKind } = require('../lib/table');
const { unzip } = require('../lib/zip');
const { buildDesign, expectedPads } = require('../lib/design');
const { generatePap } = require('../lib/pap');
const { files } = require('./fixtures');

const near = (a, b, tol = 1e-3) => assert.ok(Math.abs(a - b) <= tol, `${a} != ${b}`);

test('gerber: flashes, macro size, region, inch units', () => {
  const g = parseGerber(files()[0].data.toString());
  assert.strictEqual(g.flashes.length, 12);
  assert.strictEqual(g.regions.length, 1);
  const u = g.flashes.find((f) => f.d === '12');
  near(u.w, 1.5, 0.01); // rect 1.5 x 0.6 plus a 0.2 mm circle at (0.6, 0.25): -0.3 .. 0.35
  near(u.h, 0.65, 0.01);
  near(g.regions[0].x, 135);
  near(g.regions[0].area, 1);
  const inch = parseGerber('%FSLAX24Y24*%%MOIN*%%ADD10R,0.1X0.05*%D10*X10000Y5000D03*M02*');
  near(inch.flashes[0].x, 25.4);
  near(inch.flashes[0].y, 12.7);
  near(inch.flashes[0].w, 2.54);
  near(evalExpr('0-$2x2+1', [0, 0, 3]), -5);
});

test('gerber: layer names', () => {
  assert.strictEqual(layerKind('x-F_Paste.gtp', ''), 'paste_top');
  assert.strictEqual(layerKind('Gerber_TopPasteMaskLayer.GTP', ''), 'paste_top');
  assert.strictEqual(layerKind('Gerber_BoardOutlineLayer.GKO', ''), 'outline');
  assert.strictEqual(layerKind('a.gbr', '%TF.FileFunction,Paste,Top*%'), 'paste_top');
  assert.strictEqual(layerKind('Gerber_BottomSolderMaskLayer.GBS', ''), 'other');
});

test('tables: refs, BOM, KiCad pos, JLC CPL, UTF-16', () => {
  assert.deepStrictEqual(expandRefs('R1-R3, C5 C6'), ['R1', 'R2', 'R3', 'C5', 'C6']);
  const b = readBom('Comment,Designator,Footprint,LCSC Part #\n10k,"R1,R2",0603,C25804\n');
  assert.deepStrictEqual(b.rows[0], { refs: ['R1', 'R2'], value: '10k', footprint: '0603', pn: 'C25804' });
  const p = readPnp(files()[4].data.toString());
  assert.strictEqual(p.rows.length, 4);
  assert.strictEqual(p.rows[3].side, 'bottom');
  const cpl = readPnp('Designator,Mid X,Mid Y,Layer,Rotation\nR1,100mil,2.5mm,T,90\n');
  near(cpl.rows[0].x, 2.54);
  near(cpl.rows[0].y, 2.5);
  const u16 = Buffer.concat([Buffer.from([0xff, 0xfe]), Buffer.from('Designator\tMid X\tMid Y\tLayer\tRotation\nU1\t1\t2\tTopLayer\t0\n', 'utf16le')]);
  const t = decodeText(u16);
  assert.strictEqual(tableKind(t), 'pnp');
  assert.strictEqual(readPnp(t).rows[0].ref, 'U1');
});

test('zip: stored and deflated entries', () => {
  // build a tiny zip by hand: one deflated file
  const data = Buffer.from('hello gerber');
  const comp = zlib.deflateRawSync(data);
  const name = Buffer.from('a.gtp');
  const local = Buffer.alloc(30);
  local.writeUInt32LE(0x04034b50, 0);
  local.writeUInt16LE(8, 8);
  local.writeUInt32LE(comp.length, 18);
  local.writeUInt32LE(data.length, 22);
  local.writeUInt16LE(name.length, 26);
  const cen = Buffer.alloc(46);
  cen.writeUInt32LE(0x02014b50, 0);
  cen.writeUInt16LE(8, 10);
  cen.writeUInt32LE(comp.length, 20);
  cen.writeUInt32LE(data.length, 24);
  cen.writeUInt16LE(name.length, 28);
  cen.writeUInt32LE(0, 42);
  const cdOff = local.length + name.length + comp.length;
  const end = Buffer.alloc(22);
  end.writeUInt32LE(0x06054b50, 0);
  end.writeUInt16LE(1, 8);
  end.writeUInt16LE(1, 10);
  end.writeUInt32LE(cen.length + name.length, 12);
  end.writeUInt32LE(cdOff, 16);
  const z = Buffer.concat([local, name, comp, cen, name, end]);
  const e = unzip(z);
  assert.strictEqual(e.length, 1);
  assert.strictEqual(e[0].name, 'a.gtp');
  assert.strictEqual(e[0].data.toString(), 'hello gerber');
});

test('design: origin, pads to parts, checks, fiducials', () => {
  const d = buildDesign(files());
  near(d.width, 40);
  near(d.height, 30);
  assert.strictEqual(d.align, 'gerber');
  const r1 = d.parts.find((p) => p.ref === 'R1');
  near(r1.x, 10);
  near(r1.y, 10);
  assert.strictEqual(r1.pn, 'C25804');
  assert.strictEqual(r1.pads.length, 2);
  assert.ok(r1.defaultOn);
  const u1 = d.parts.find((p) => p.ref === 'U1');
  assert.strictEqual(u1.pads.length, 8);
  assert.strictEqual(u1.expected, 8);
  const r9 = d.parts.find((p) => p.ref === 'R9');
  assert.ok(!r9.defaultOn);
  assert.ok(r9.warnings.includes('bottom side'));
  // the test point region has no part
  assert.strictEqual(d.pads.filter((p) => p.part < 0).length, 1);
  // fiducial (isolated round copper, no paste)
  assert.ok(d.fiducials.some((f) => Math.abs(f.x - 3) < 0.01 && Math.abs(f.y - 3) < 0.01));
  assert.strictEqual(expectedPads('SOT-23-5'), 5);
  assert.strictEqual(expectedPads('C_0805_2012Metric'), 2);
});

test('design: PnP relative to the board corner is detected', () => {
  const f = files();
  f[4] = { name: 'cpl.csv', data: Buffer.from('Designator,Mid X,Mid Y,Layer,Rotation\nR1,10mm,10mm,Top,90\nC1,20mm,10mm,Top,0\nU1,25,20,Top,180\n') };
  const d = buildDesign(f);
  assert.strictEqual(d.align, 'board');
  assert.strictEqual(d.parts.find((p) => p.ref === 'U1').pads.length, 8);
});

const SETTINGS = { job: { pasteAmount: 0.5, refArea: 0.6, thickness: 1.6, pasteHeight: 0.3, placeHeight: 0, safeHeight: 5, prepare: 'HOME\nVACUUM ON', park: 'VACUUM OFF' }, rotation: { C7593: -90 }, nozzle: { C7593: 'CN220' } };

test('pap: one board', () => {
  const d = buildDesign(files());
  const project = { name: 'test', designs: [{ id: 'a', state: {} }], boards: [{ design: 'a', name: 'B1', x: 20, y: 30, locate: 'fiducials', fiducials: [[3, 3], [37, 27]] }], options: {} };
  const g = generatePap(project, { a: d }, SETTINGS);
  assert.deepStrictEqual(g.stats, { boards: 1, parts: 3, dots: 12, feeders: 3 });
  assert.match(g.text, /\[part R1\]\nfeeder = C25804 .*\nat = 10, 10\nrotation = 90\npaste = /);
  assert.match(g.text, /\[part U1\]\nfeeder = C7593.*\nat = 25, 20\nrotation = 90\nnozzle = CN220\n/); // 180 - 90
  assert.match(g.text, /\[func board_1\].*\nORIGIN X20 Y30\nFIDUCIALS 3, 3 ; 37, 27\n/);
  assert.match(g.text, /run_before = board_1/);
  assert.ok(!/R9/.test(g.text));
  for (const l of g.text.split('\n')) assert.ok(l.length <= 120, l);
});

test('pap: several boards, disabled part paste, too many dots', () => {
  const d = buildDesign(files());
  const project = {
    name: 'multi',
    designs: [{ id: 'a', state: { C1: false } }],
    boards: [
      { design: 'a', name: 'B1', x: 20, y: 30, locate: 'corners' },
      { design: 'a', name: 'B2', x: 70, y: 30, locate: 'none' },
    ],
    options: { pasteDisabled: true },
  };
  const g = generatePap(project, { a: d }, SETTINGS);
  assert.strictEqual(g.stats.parts, 4);
  assert.match(g.text, /\[part R1\/1\]/);
  assert.match(g.text, /\[part U1\/2\]/);
  assert.match(g.text, /\[func board_2\].*\nORIGIN X70 Y30\nHEAD 1\nMOVE /);
  assert.match(g.text, /\[func board_1\].*\nORIGIN X20 Y30\nLOCATE_BOARD\nHEAD 1\n/);
  // C1 off but its two pads and the test point are pasted in the board function: 3 dots x 4 lines
  const b2 = g.text.split('[func board_2]')[1].split('\n\n')[0];
  assert.strictEqual((b2.match(/^PASTE /gm) || []).length, 3);
  assert.ok(!/\[part C1/.test(g.text));
});

test('pap: board without parts hands its function on', () => {
  const d = buildDesign(files());
  const project = {
    name: 'x',
    designs: [{ id: 'a', state: { R1: false, C1: false, U1: false } }, { id: 'b', state: {} }],
    boards: [
      { design: 'a', x: 0, y: 0, locate: 'none' },
      { design: 'b', x: 50, y: 0, locate: 'none' },
    ],
    options: {},
  };
  const g = generatePap(project, { a: d, b: d }, SETTINGS);
  assert.match(g.text, /\[part C1\/2\][^[]*run_before = board_1, board_2/); // first part of board 2 (sorted by part number)
});
