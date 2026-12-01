'use strict';
// The EasyEDA Pro example in testing/: Lighting-Strip (39 WS2812B in a row, BOM + PnP as .xlsx, Gerber zip)
const test = require('node:test');
const assert = require('node:assert');
const fs = require('node:fs');
const path = require('node:path');
const { xlsxToCsv } = require('../lib/xlsx');
const { unzip } = require('../lib/zip');
const { readBom, readPnp, tableKind } = require('../lib/table');
const { buildDesign, expectedPads } = require('../lib/design');
const { generatePap } = require('../lib/pap');

const T = path.join(__dirname, '..', 'testing');
const F = (n) => path.join(T, `Lighting-Strip_${n}`);
const skip = !fs.existsSync(F('BOM.xlsx')) && 'testing/Lighting-Strip_* missing';
const tables = () => ['BOM.xlsx', 'PickAndPlace.xlsx'].map((n) => ({ name: `Lighting-Strip_${n}`, data: fs.readFileSync(F(n)) }));

test('xlsx: EasyEDA BOM and PnP', { skip }, () => {
  const bom = xlsxToCsv(fs.readFileSync(F('BOM.xlsx')));
  assert.strictEqual(tableKind(bom), 'bom');
  const b = readBom(bom);
  const leds = b.rows.find((r) => r.refs.includes('LED1'));
  assert.strictEqual(leds.refs.length, 39); // "LED1,LED2,..." in one cell
  assert.strictEqual(leds.pn, 'C114586'); // Supplier Part (LCSC), not Manufacturer Part
  const pnp = xlsxToCsv(fs.readFileSync(F('PickAndPlace.xlsx')));
  assert.strictEqual(tableKind(pnp), 'pnp');
  const p = readPnp(pnp);
  const led = p.rows.find((r) => r.ref === 'LED1');
  assert.strictEqual(led.side, 'top');
  assert.strictEqual(led.rot, 90);
});

test('design: repeating LEDs all get their 6 pads, solder joints none', { skip }, () => {
  const files = unzip(fs.readFileSync(F('Gerber.zip'))).concat(tables());
  const d = buildDesign(files);
  assert.deepStrictEqual(d.warnings, []);
  const leds = d.parts.filter((p) => /^LED\d+$/.test(p.ref));
  assert.strictEqual(leds.length, 39);
  for (const p of leds) {
    assert.strictEqual(p.pads.length, 6, p.ref);
    assert.ok(p.defaultOn, p.ref);
  }
  for (const p of d.parts.filter((x) => /^Conn/.test(x.ref))) assert.strictEqual(p.pads.length, 0, p.ref);
  assert.strictEqual(d.pads.filter((q) => q.part < 0).length, 0);
  const g = generatePap({ name: 'strip', designs: [{ id: 'a', state: {} }], boards: [{ design: 'a', x: 20, y: 30, locate: 'none' }], options: {} }, { a: d }, { job: {} });
  assert.deepStrictEqual(g.stats, { boards: 1, parts: 39, dots: 234, feeders: 1 });
  assert.match(g.text, /\[feeders\]\nC114586\n/);
});

test('design: BOM + PnP only (no Gerber) can still be placed', { skip }, () => {
  const d = buildDesign(tables());
  assert.strictEqual(d.parts.filter((p) => p.defaultOn).length, 39);
  assert.ok(d.warnings.some((w) => /No Gerber files/.test(w)));
});

test('footprint names: EasyEDA separators, through-hole', () => {
  assert.strictEqual(expectedPads('SOT-23-6_L2.9-W1.6-P0.95-LS2.8-BL'), 6);
  assert.strictEqual(expectedPads('SMA_L4.3-W2.6-LS5.2-RD'), 2);
  assert.strictEqual(expectedPads('HDR-TH_3P-P2.54-V-M'), 0);
  assert.strictEqual(expectedPads('Capacitor_THT:CP_Radial_D4.0mm_P1.50mm'), 0);
  assert.strictEqual(expectedPads('Package_SO:SOIC-8_3.9x4.9mm_P1.27mm'), 8);
  assert.strictEqual(expectedPads('LED-SMD_4P-L5.0-W5.0-BL_TC5050RGB'), null); // 4 pins but 6 paste pads: learnt
});
