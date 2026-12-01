'use strict';
// A small KiCad-style board for the tests: 40 x 30 mm, origin of the CAD at (100, -80) (Gerber and PnP the same),
// R1 0603 at (110, -70) rotated 90, C1 0402 at (120, -70), U1 SOIC-8 at (125, -60) (8 pads, rounded-rect macro),
// a fiducial (copper only) at (103, -77), a test-point pad without part at (135, -55).
const mm = (v) => Math.round(v * 1e6).toString(); // FSLAX46Y46

function gerber(fn, body, extraHead = '') {
  return [
    'G04 test*',
    `%TF.FileFunction,${fn}*%`,
    '%FSLAX46Y46*%',
    '%MOMM*%',
    '%AMRoundRect*0 rectangle with rounded corners*21,1,$1,$2,0,0,0*1,1,$3,$4,$5*%',
    '%ADD10R,0.9X0.95*%',
    '%ADD11R,0.6X0.5*%',
    '%ADD12RoundRect,1.5X0.6X0.2X0.6X0.25*%',
    '%ADD13C,1.0*%',
    '%ADD14C,0.1*%',
    extraHead,
    'G75*',
    body,
    'M02*',
  ]
    .filter(Boolean)
    .join('\n');
}

function padsBody() {
  const out = [];
  // R1 at (110, -70), rot 90: pads above and below
  out.push('D10*', `X${mm(110)}Y${mm(-69.2)}D03*`, `X${mm(110)}Y${mm(-70.8)}D03*`);
  // C1 at (120, -70): pads left / right
  out.push('D11*', `X${mm(119.52)}Y${mm(-70)}D03*`, `X${mm(120.48)}Y${mm(-70)}D03*`);
  // U1 at (125, -60): 2 x 4 pads, pitch 1.27, rows at +-2.7
  out.push('D12*');
  for (const sx of [-2.7, 2.7]) for (let i = 0; i < 4; i++) out.push(`X${mm(125 + sx)}Y${mm(-60 + (i - 1.5) * 1.27)}D03*`);
  // test point (no part) as a region
  out.push('G36*', `X${mm(134.5)}Y${mm(-55.5)}D02*`, `G01X${mm(135.5)}Y${mm(-55.5)}D01*`, `X${mm(135.5)}Y${mm(-54.5)}D01*`, `X${mm(134.5)}Y${mm(-54.5)}D01*`, `X${mm(134.5)}Y${mm(-55.5)}D01*`, 'G37*');
  return out.join('\n');
}

function files() {
  const paste = gerber('Paste,Top', padsBody());
  const copper = gerber('Copper,L1,Top', padsBody() + `\nD13*\nX${mm(103)}Y${mm(-77)}D03*`);
  const outline = gerber(
    'Profile,NP',
    ['D14*', `X${mm(100)}Y${mm(-80)}D02*`, `G01X${mm(140)}Y${mm(-80)}D01*`, `X${mm(140)}Y${mm(-50)}D01*`, `X${mm(100)}Y${mm(-50)}D01*`, `X${mm(100)}Y${mm(-80)}D01*`].join('\n'),
  );
  const bom = ['Comment,Designator,Footprint,Quantity,LCSC', '10k,R1,Resistor_SMD:R_0603_1608Metric,1,C25804', '100n,C1,Capacitor_SMD:C_0402_1005Metric,1,C1525', 'NE555,U1,Package_SO:SOIC-8_3.9x4.9mm_P1.27mm,1,C7593', 'fid,FID1,Fiducial,1,'].join('\r\n');
  const pos = [
    '### Footprint positions - created on test ###',
    '## Unit = mm, Angle = deg.',
    '## Side : top',
    '# Ref     Val       Package                PosX       PosY       Rot  Side',
    'R1        10k       R_0603_1608Metric    110.0000   -70.0000   90.0000  top',
    'C1        100n      C_0402_1005Metric    120.0000   -70.0000    0.0000  top',
    'U1        NE555     SOIC-8_3.9x4.9mm     125.0000   -60.0000  180.0000  top',
    'R9        1k        R_0603_1608Metric    130.0000   -70.0000    0.0000  bottom',
    '## End',
  ].join('\n');
  return [
    { name: 'board-F_Paste.gtp', data: Buffer.from(paste) },
    { name: 'board-F_Cu.gtl', data: Buffer.from(copper) },
    { name: 'board-Edge_Cuts.gm1', data: Buffer.from(outline) },
    { name: 'board-bom.csv', data: Buffer.from(bom) },
    { name: 'board-top.pos', data: Buffer.from(pos) },
  ];
}

module.exports = { files };
