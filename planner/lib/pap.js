'use strict';
// .pap writer (pap-format.md): one job with one or more boards on the bed.
//   generatePap(project, designs, settings) -> { text, name, warnings, stats }
// project:  { name, boards: [{ design, name, x, y, locate: 'fiducials'|'corners'|'none', fiducials: [[x, y]] }],
//             designs: [{ id, state: { REF: true|false } }], options: { pasteDisabled } }
// designs:  { <id>: buildDesign() result }
// settings: { job: { pasteAmount, refArea, thickness, pasteHeight, placeHeight, safeHeight, speed, prepare, park },
//             rotation: { PN: deg }, nozzle: { PN: name } }

const LINE_MAX = 120;
const MAX_FUNCS = 32;
const MAX_HOOKS = 4;
const MAX_DOTS = 16;
const REF_MAX = 7;

const fmt = (v) => {
  const s = (Math.round(v * 1000) / 1000).toFixed(3).replace(/\.?0+$/, '');
  return s === '-0' ? '0' : s;
};

function normRot(r) {
  let a = ((r % 360) + 360) % 360;
  if (a > 180) a -= 360;
  return Math.round(a * 1000) / 1000;
}

function cleanText(s) {
  return String(s || '').replace(/[\r\n#\[\]]/g, ' ').replace(/\s+/g, ' ').trim();
}

function partEnabled(design, state, p) {
  if (state && Object.prototype.hasOwnProperty.call(state, p.ref)) return !!state[p.ref];
  return !!p.defaultOn;
}

// Order dots so the paste head travels a short way (nearest neighbour from the lower left)
function orderDots(dots) {
  const rest = dots.slice();
  const out = [];
  let cur = { x: 0, y: 0 };
  while (rest.length) {
    let bi = 0, bd = Infinity;
    for (let i = 0; i < rest.length; i++) {
      const d = (rest[i].x - cur.x) ** 2 + (rest[i].y - cur.y) ** 2;
      if (d < bd) (bd = d), (bi = i);
    }
    cur = rest.splice(bi, 1)[0];
    out.push(cur);
  }
  return out;
}

function generatePap(project, designs, settings) {
  const job = { pasteAmount: 0.5, refArea: 0.6, thickness: 1.6, pasteHeight: 0.3, placeHeight: 0, safeHeight: 5, speed: 0, ...(settings.job || {}) };
  const rotation = settings.rotation || {};
  const nozzle = settings.nozzle || {};
  const warnings = [];
  const boards = (project.boards || []).filter((b) => designs[b.design]);
  if (!boards.length) return { text: '', name: '', warnings: ['No board on the bed: add a board first.'], stats: {} };
  const multi = boards.length > 1;
  const pasteDisabled = !!(project.options && project.options.pasteDisabled);
  const designState = {};
  for (const d of project.designs || []) designState[d.id] = d.state || {};

  const amountFor = (area) => {
    const k = Math.min(2.5, Math.max(0.3, (area || job.refArea) / job.refArea));
    return Math.round(job.pasteAmount * k * 100) / 100;
  };

  const feeders = [];
  const funcs = []; // { name, lines }
  const boardBlocks = []; // per board: { funcName, parts: [{ header, lines }] }
  let partCount = 0, dotCount = 0;

  boards.forEach((b, bi) => {
    const k = bi + 1;
    const d = designs[b.design];
    const state = designState[b.design];
    const fname = `board_${k}`;
    const fl = [`ORIGIN X${fmt(b.x)} Y${fmt(b.y)}`];
    const fid = (b.fiducials || []).filter((p) => Array.isArray(p) && p.length >= 2).slice(0, 3);
    if (b.locate === 'fiducials') {
      if (fid.length >= 2) fl.push(`FIDUCIALS ${fid.map((p) => `${fmt(p[0])}, ${fmt(p[1])}`).join(' ; ')}`);
      else {
        warnings.push(`${b.name || fname}: fewer than 2 fiducials chosen, the corners are photographed instead.`);
        fl.push('LOCATE_BOARD');
      }
    } else if (b.locate === 'corners') fl.push('LOCATE_BOARD');
    const extraDots = []; // pasted in the board function: disabled parts' pads, parts with too many dots
    const parts = [];
    const enabled = d.parts.filter((p) => p.side === 'top' && partEnabled(d, state, p));
    for (const p of enabled) {
      if (!p.pn) {
        warnings.push(`${p.ref}${multi ? ` (board ${k})` : ''}: no part number, not placed.`);
        continue;
      }
      if (/[\r\n#]/.test(p.pn) || p.pn.length > 60) {
        warnings.push(`${p.ref}: part number "${p.pn}" can't be used as a feeder name, not placed.`);
        continue;
      }
      parts.push(p);
    }
    if (pasteDisabled && d.hasPaste)
      for (const p of d.parts)
        if (p.side === 'top' && !partEnabled(d, state, p) && !p.isFiducial)
          for (const i of p.pads) extraDots.push({ x: d.pads[i].x, y: d.pads[i].y, area: d.pads[i].area });
    if (pasteDisabled && d.hasPaste)
      for (let i = 0; i < d.pads.length; i++) if (d.pads[i].part < 0) extraDots.push({ x: d.pads[i].x, y: d.pads[i].y, area: d.pads[i].area });

    parts.sort((a, c) => (a.pn < c.pn ? -1 : a.pn > c.pn ? 1 : a.y - c.y || a.x - c.x));
    const usedRefs = new Set();
    const block = { funcName: fname, parts: [], board: b, k };
    for (const p of parts) {
      let ref = multi ? `${p.ref}/${k}` : p.ref;
      ref = ref.replace(/[\s\[\]#]/g, '_');
      if (ref.length > REF_MAX) {
        const short = ref.slice(0, REF_MAX);
        warnings.push(`${ref}: name longer than ${REF_MAX} characters, shown as ${short}.`);
        ref = short;
      }
      if (usedRefs.has(ref.toUpperCase())) warnings.push(`${ref}: the same name twice on board ${k}.`);
      usedRefs.add(ref.toUpperCase());
      if (!feeders.includes(p.pn)) feeders.push(p.pn);
      const lines = [];
      const comment = cleanText(`${p.value} ${p.footprint}`);
      let fl2 = `feeder = ${p.pn}`;
      if (comment) fl2 = `${fl2}   # ${comment}`.slice(0, LINE_MAX);
      lines.push(fl2);
      lines.push(`at = ${fmt(p.x)}, ${fmt(p.y)}`);
      const rot = normRot((p.rot || 0) + (+rotation[p.pn] || 0));
      if (rot) lines.push(`rotation = ${fmt(rot)}`);
      if (nozzle[p.pn]) lines.push(`nozzle = ${cleanText(nozzle[p.pn])}`);
      if (d.hasPaste && p.pads.length) {
        const dots = orderDots(p.pads.map((i) => d.pads[i]));
        const meanArea = dots.reduce((s, q) => s + (q.area || 0), 0) / dots.length;
        const pl = `paste = ${dots.map((q) => `${fmt(q.x)}, ${fmt(q.y)}`).join(' ; ')}`;
        if (pl.length <= LINE_MAX && dots.length <= MAX_DOTS) {
          lines.push(pl);
          const amt = amountFor(meanArea);
          if (amt !== job.pasteAmount) lines.push(`paste_amount = ${fmt(amt)}`);
          dotCount += dots.length;
        } else for (const q of dots) extraDots.push(q);
      }
      block.parts.push({ header: `[part ${ref}]`, lines });
      partCount++;
    }
    if (extraDots.length) {
      fl.push('HEAD 1');
      for (const q of orderDots(extraDots)) {
        fl.push(`MOVE X${fmt(q.x)} Y${fmt(q.y)} Z${fmt(job.safeHeight)}`);
        fl.push(`Z ${fmt(job.pasteHeight)}`);
        fl.push(`PASTE ${fmt(amountFor(q.area))}`);
        fl.push(`Z ${fmt(job.safeHeight)}`);
      }
      dotCount += extraDots.length;
    }
    funcs.push({ name: fname, lines: fl, comment: `${b.name || 'board ' + k}: ${d.name || ''}`.trim() });
    boardBlocks.push(block);
  });

  // Board functions hook onto the first part of their board; a board without parts hands its function on
  let pending = [];
  for (const blk of boardBlocks) {
    pending.push(blk.funcName);
    if (blk.parts.length) {
      blk.hooks = pending;
      pending = [];
    }
  }
  const jobBefore = ['prepare'];
  const jobAfter = [...pending, 'park'];
  for (const blk of boardBlocks)
    if (blk.hooks && blk.hooks.length > MAX_HOOKS) {
      warnings.push(`Too many boards without parts before board ${blk.k}: only ${MAX_HOOKS} functions can run before one part.`);
      blk.hooks = blk.hooks.slice(-MAX_HOOKS);
    }
  if (jobAfter.length > MAX_HOOKS) warnings.push('Too many boards without parts at the end of the job.');
  if (funcs.length + 2 > MAX_FUNCS) warnings.push(`${funcs.length + 2} functions: the machine allows ${MAX_FUNCS} (at most ${MAX_FUNCS - 2} boards).`);
  if (!partCount) warnings.push('No part is switched on.');

  // ---- text
  const out = [];
  const name = cleanText(project.name || 'job').slice(0, 23) || 'job';
  out.push(`# ${name}: written by pap-planner ${new Date().toISOString().slice(0, 16).replace('T', ' ')}`);
  out.push(`# ${boards.length} board(s), ${partCount} parts, ${dotCount} paste dots`);
  out.push('');
  out.push('[job]');
  out.push(`name = ${name}`);
  if (+job.speed > 0) out.push(`speed = ${fmt(+job.speed)}`);
  out.push(`paste_amount = ${fmt(job.pasteAmount)}`);
  out.push(`run_before = ${jobBefore.join(', ')}`);
  out.push(`run_after = ${jobAfter.slice(-MAX_HOOKS).join(', ')}`);
  out.push('');
  out.push('[board]');
  out.push('coords = relative');
  out.push(`origin = ${fmt(boards[0].x)}, ${fmt(boards[0].y)}`);
  out.push(`thickness = ${fmt(job.thickness)}`);
  out.push(`paste_height = ${fmt(job.pasteHeight)}`);
  out.push(`place_height = ${fmt(job.placeHeight)}`);
  out.push(`safe_height = ${fmt(job.safeHeight)}`);
  out.push('');
  out.push('[feeders]');
  for (const f of feeders) out.push(f);
  out.push('');
  const userFunc = (fname, text) => {
    out.push(`[func ${fname}]`);
    for (const l of String(text || '').split(/\r?\n/)) if (l.trim()) out.push(l.trim().slice(0, LINE_MAX));
    out.push('');
  };
  userFunc('prepare', job.prepare != null ? job.prepare : 'HOME\nVACUUM_VALVE OFF\nVACUUM ON');
  userFunc('park', job.park != null ? job.park : 'HEAD 2\nVACUUM OFF\nVACUUM_VALVE OFF');
  for (const f of funcs) {
    out.push(`[func ${f.name}]${f.comment ? `   # ${cleanText(f.comment)}` : ''}`.slice(0, LINE_MAX));
    out.push(...f.lines);
    out.push('');
  }
  for (const blk of boardBlocks)
    blk.parts.forEach((p, i) => {
      out.push(p.header);
      out.push(...p.lines);
      if (i === 0 && blk.hooks) out.push(`run_before = ${blk.hooks.join(', ')}`);
      out.push('');
    });
  for (const l of out) if (l.length > LINE_MAX) warnings.push(`A line is longer than ${LINE_MAX} characters: ${l.slice(0, 40)}...`);
  return { text: out.join('\n'), name, warnings, stats: { boards: boards.length, parts: partCount, dots: dotCount, feeders: feeders.length } };
}

module.exports = { generatePap, normRot, fmt };
