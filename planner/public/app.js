'use strict';
// PAP Planner front end: Board (import, parts, bed, .pap), Machine (cameras, status, job lines), Feeders, Settings.
const $ = (id) => document.getElementById(id);
const el = (tag, attrs = {}, ...kids) => {
  const e = document.createElement(tag);
  for (const [k, v] of Object.entries(attrs)) {
    if (k === 'class') e.className = v;
    else if (k.startsWith('on')) e.addEventListener(k.slice(2), v);
    else if (k === 'text') e.textContent = v;
    else if (v === true) e.setAttribute(k, '');
    else if (v !== false && v != null) e.setAttribute(k, v);
  }
  for (const c of kids.flat()) if (c != null) e.append(c instanceof Node ? c : document.createTextNode(String(c)));
  return e;
};

const S = {
  settings: null,
  projects: [],
  p: localStorage.getItem('planner.project') || '',
  project: null,
  designs: {},
  selDesign: '',
  selBoard: -1,
  pi: { connected: false },
  job: {},
  status: {},
  lines: { file: '', rows: [] },
  feeders: [],
  view: null,
  hover: -1,
};

async function api(method, url, body, raw) {
  const opt = { method, headers: {} };
  if (body !== undefined) {
    if (raw) opt.body = body;
    else {
      opt.body = JSON.stringify(body);
      opt.headers['Content-Type'] = 'application/json';
    }
  }
  const r = await fetch(url, opt);
  const t = await r.text();
  let j;
  try {
    j = JSON.parse(t);
  } catch {
    j = { ok: false, error: t };
  }
  if (!r.ok) throw new Error(j.error || `HTTP ${r.status}`);
  return j;
}
const pq = () => `p=${encodeURIComponent(S.p)}`;

function log(text, cls = '') {
  const box = $('log');
  const atEnd = box.scrollTop + box.clientHeight >= box.scrollHeight - 4;
  box.append(el('div', { class: cls, text }));
  while (box.childNodes.length > 400) box.firstChild.remove();
  if (atEnd) box.scrollTop = box.scrollHeight;
}

async function piCmd(line, timeout) {
  log('> ' + line, 'me');
  const r = await api('POST', '/api/pi/cmd', { line, timeout });
  for (const rec of r.records || []) log(rec.type === '|' ? '|' + rec.text : `${rec.type} ${Object.entries(rec.f || {}).map(([k, v]) => `${k}=${v}`).join(' ')}`);
  log(r.ok ? 'ok' : 'error ' + r.error, r.ok ? '' : 'err');
  return r;
}

// ---------------------------------------------------------------- tabs
for (const b of document.querySelectorAll('nav button'))
  b.onclick = () => {
    for (const x of document.querySelectorAll('nav button')) x.classList.toggle('on', x === b);
    for (const t of document.querySelectorAll('.tab')) t.classList.toggle('on', t.id === 'tab-' + b.dataset.tab);
    if (b.dataset.tab === 'board') draw();
    if (b.dataset.tab === 'feeders') loadFeeders();
    if (b.dataset.tab === 'machine') {
      camLoop();
      if (!$('jobFile').options.length) loadJobList();
    }
  };
const tabOn = (name) => $('tab-' + name).classList.contains('on');

// ---------------------------------------------------------------- projects
async function loadProjects() {
  S.projects = await api('GET', '/api/projects');
  const sel = $('projectSel');
  sel.innerHTML = '';
  if (!S.projects.length) sel.append(el('option', { value: '', text: '(no project)' }));
  for (const p of S.projects) sel.append(el('option', { value: p.name, text: p.name }));
  if (!S.projects.some((p) => p.name === S.p)) S.p = S.projects[0] ? S.projects[0].name : '';
  sel.value = S.p;
  await openProject(S.p);
}
$('projectSel').onchange = () => openProject($('projectSel').value);
$('newProject').onclick = async () => {
  const name = prompt('Name of the new project (= job name):');
  if (!name) return;
  try {
    const pr = await api('POST', '/api/projects', { name });
    S.p = pr.name;
    await loadProjects();
  } catch (e) {
    alert(e.message);
  }
};
$('delProject').onclick = async () => {
  if (!S.p || !confirm(`Delete project "${S.p}" with its files?`)) return;
  await api('DELETE', '/api/project?' + pq());
  S.p = '';
  await loadProjects();
};

async function openProject(name) {
  S.p = name;
  localStorage.setItem('planner.project', name);
  S.project = null;
  S.designs = {};
  S.selDesign = '';
  S.selBoard = -1;
  if (name) {
    S.project = await api('GET', '/api/project?' + pq());
    for (const d of S.project.designs) await loadDesign(d.id);
    S.selDesign = S.project.designs[0] ? S.project.designs[0].id : '';
    if (S.project.boards.length) S.selBoard = 0;
  }
  S.view = null;
  renderBoardTab();
}

async function loadDesign(id) {
  try {
    S.designs[id] = await api('GET', `/api/design?${pq()}&d=${encodeURIComponent(id)}`);
  } catch (e) {
    S.designs[id] = null;
    console.warn(e);
  }
}

let saveTimer = null;
function saveProject() {
  clearTimeout(saveTimer);
  saveTimer = setTimeout(async () => {
    if (!S.project) return;
    const { designs, boards, options, lastUpload } = S.project;
    try {
      await api('PUT', '/api/project?' + pq(), { designs, boards, options, lastUpload });
    } catch (e) {
      $('jobMsg').textContent = 'Not saved: ' + e.message;
    }
  }, 300);
}
const projDesign = (id) => S.project && S.project.designs.find((d) => d.id === id);

// ---------------------------------------------------------------- board tab
function renderBoardTab() {
  const has = !!S.project;
  $('addDesign').disabled = $('addBoard').disabled = !has;
  renderDesignList();
  renderDesignBox();
  renderParts();
  renderBed();
  renderPns();
  draw();
}

function renderDesignList() {
  const box = $('designList');
  box.innerHTML = '';
  if (!S.project) return;
  for (const d of S.project.designs) {
    const des = S.designs[d.id];
    const n = des ? des.parts.filter((p) => partOn(d, p)).length : 0;
    box.append(
      el(
        'div',
        { class: 'item' + (d.id === S.selDesign ? ' sel' : ''), onclick: () => ((S.selDesign = d.id), (S.view = null), renderBoardTab()) },
        el('span', { style: 'flex:1', text: d.name }),
        el('span', { class: 'muted small', text: des ? `${n}/${des.parts.length} parts` : 'no files' }),
        el('button', {
          class: 'small ghost',
          title: 'Remove this design',
          text: '✕',
          onclick: async (ev) => {
            ev.stopPropagation();
            if (!confirm(`Remove design "${d.name}" and its files?`)) return;
            S.project = await api('DELETE', `/api/design?${pq()}&d=${encodeURIComponent(d.id)}`);
            delete S.designs[d.id];
            if (S.selDesign === d.id) S.selDesign = S.project.designs[0] ? S.project.designs[0].id : '';
            renderBoardTab();
          },
        }),
      ),
    );
  }
  if (!S.project.designs.length) box.append(el('div', { class: 'muted small', text: 'A design is one board (Gerber + BOM + PnP). Add one.' }));
}

$('addDesign').onclick = async () => {
  const name = prompt('Design name (the board):', S.project.designs.length ? '' : S.p);
  if (!name) return;
  const before = new Set(S.project.designs.map((d) => d.id));
  S.project = await api('POST', '/api/design?' + pq(), { name });
  const d = S.project.designs.find((x) => !before.has(x.id));
  S.selDesign = d.id;
  S.designs[d.id] = null;
  if (!S.project.boards.length) {
    S.project.boards.push({ design: d.id, name: 'Board 1', x: 20, y: 30, locate: 'fiducials', fiducials: [] });
    S.selBoard = 0;
    saveProject();
  }
  renderBoardTab();
};

const KINDS = ['paste_top', 'outline', 'copper_top', 'mask_top', 'silk_top', 'paste_bottom', 'copper_bottom', 'bom', 'pnp', 'gerber', 'other'];

function renderDesignBox() {
  const d = projDesign(S.selDesign);
  $('designBox').hidden = !d;
  if (!d) return;
  const des = S.designs[d.id];
  const fl = $('fileList');
  fl.innerHTML = '';
  for (const l of des ? des.layers : []) {
    const sel = el('select', { title: 'What this file is' }, KINDS.map((k) => el('option', { value: k, text: k, selected: k === l.kind })));
    sel.onchange = () => {
      d.overrides = d.overrides || {};
      d.overrides.layers = { ...(d.overrides.layers || {}), [l.file]: sel.value };
      saveAndReload(d);
    };
    fl.append(
      el(
        'div',
        { class: 'filerow' },
        el('span', { title: l.file, text: l.file }),
        sel,
        el('button', {
          class: 'small ghost',
          text: '✕',
          title: 'Delete file',
          onclick: async () => {
            await api('DELETE', `/api/design/file?${pq()}&d=${encodeURIComponent(d.id)}&name=${encodeURIComponent(l.file)}`);
            await loadDesign(d.id);
            renderBoardTab();
          },
        }),
      ),
    );
  }
  if (!des || !des.layers.length) fl.append(el('div', { class: 'muted small', text: 'No files yet.' }));
  // columns
  const cb = $('colBox');
  cb.innerHTML = '';
  const colSel = (label, info, field, key) => {
    if (!info) return [];
    const s = el('select', {}, el('option', { value: '', text: '(auto)' }), info.header.map((h, i) => el('option', { value: i, text: h || `col ${i + 1}` })));
    const ov = (d.overrides && d.overrides[key]) || {};
    s.value = ov[field] != null ? ov[field] : '';
    if (s.value === '' && info.cols[field] >= 0) s.options[0].text = `(auto: ${info.header[info.cols[field]]})`;
    else if (s.value === '') s.options[0].text = '(auto: not found)';
    s.onchange = () => {
      d.overrides = d.overrides || {};
      d.overrides[key] = { ...(d.overrides[key] || {}), [field]: s.value === '' ? undefined : +s.value };
      saveAndReload(d);
    };
    return [el('span', { text: label }), s];
  };
  if (des && des.bom)
    cb.append(el('div', { class: 'muted small', text: 'BOM: ' + des.bom.file }), el('div', { class: 'colgrid' }, colSel('Designators', des.bom, 'refs', 'bomCols'), colSel('Value', des.bom, 'value', 'bomCols'), colSel('Footprint', des.bom, 'footprint', 'bomCols'), colSel('Part number', des.bom, 'pn', 'bomCols')));
  if (des && des.pnp) {
    const units = el('select', {}, ['', 'mm', 'mil', 'in'].map((u) => el('option', { value: u, text: u || `(auto: ${des.pnp.units})` })));
    units.value = (d.overrides && d.overrides.pnpUnits) || '';
    units.onchange = () => ((d.overrides = { ...(d.overrides || {}), pnpUnits: units.value }), saveAndReload(d));
    const org = el('select', {}, [['', `(auto: ${des.align === 'gerber' ? 'same as Gerber' : 'board corner'})`], ['gerber', 'same as Gerber'], ['board', 'board corner']].map(([v, t]) => el('option', { value: v, text: t })));
    org.value = (d.overrides && d.overrides.pnpOrigin) || '';
    org.onchange = () => ((d.overrides = { ...(d.overrides || {}), pnpOrigin: org.value }), saveAndReload(d));
    cb.append(
      el('div', { class: 'muted small', style: 'margin-top:6px', text: 'PnP: ' + des.pnp.file }),
      el('div', { class: 'colgrid' }, colSel('Designator', des.pnp, 'ref', 'pnpCols'), colSel('X', des.pnp, 'x', 'pnpCols'), colSel('Y', des.pnp, 'y', 'pnpCols'), colSel('Rotation', des.pnp, 'rot', 'pnpCols'), colSel('Side', des.pnp, 'side', 'pnpCols'), el('span', { text: 'Units' }), units, el('span', { text: 'Origin' }), org),
    );
  }
  if (!cb.childNodes.length) cb.append(el('div', { class: 'muted small', text: 'Drop a BOM and a PnP file first.' }));
  $('designWarn').textContent = des ? des.warnings.join('\n') : '';
}

async function saveAndReload(d) {
  clearTimeout(saveTimer);
  const { designs, boards, options, lastUpload } = S.project;
  await api('PUT', '/api/project?' + pq(), { designs, boards, options, lastUpload });
  await loadDesign(d.id);
  renderBoardTab();
}

// files
async function uploadFiles(files) {
  const d = projDesign(S.selDesign);
  if (!d) return alert('Add a design first.');
  $('drop').textContent = 'Reading ...';
  for (const f of files) await api('POST', `/api/design/file?${pq()}&d=${encodeURIComponent(d.id)}&name=${encodeURIComponent(f.name)}`, await f.arrayBuffer(), true);
  $('drop').innerHTML = 'Drop Gerber files / zip, BOM and PnP here<br><small>or <label class="link">choose files<input id="fileInput" type="file" multiple hidden></label></small>';
  bindFileInput();
  await loadDesign(d.id);
  S.view = null;
  renderBoardTab();
}
function bindFileInput() {
  $('fileInput').onchange = (e) => uploadFiles([...e.target.files]);
}
bindFileInput();
const drop = $('drop');
drop.ondragover = (e) => (e.preventDefault(), drop.classList.add('over'));
drop.ondragleave = () => drop.classList.remove('over');
drop.ondrop = (e) => {
  e.preventDefault();
  drop.classList.remove('over');
  uploadFiles([...e.dataTransfer.files]);
};
// dropping anywhere on the board view works too
$('boardCanvas').ondragover = (e) => e.preventDefault();
$('boardCanvas').ondrop = (e) => (e.preventDefault(), uploadFiles([...e.dataTransfer.files]));

// parts
function partOn(d, p) {
  if (d.state && Object.prototype.hasOwnProperty.call(d.state, p.ref)) return !!d.state[p.ref];
  return !!p.defaultOn;
}
function setPart(d, p, on) {
  d.state = d.state || {};
  if (on === !!p.defaultOn) delete d.state[p.ref];
  else d.state[p.ref] = on;
}
function shownParts(des) {
  const f = $('partFilter').value.trim().toLowerCase();
  return des.parts.filter((p) => p.side === 'top' && (!f || `${p.ref} ${p.value} ${p.pn} ${p.footprint}`.toLowerCase().includes(f)));
}

function renderParts() {
  const d = projDesign(S.selDesign);
  const des = d && S.designs[d.id];
  $('partsBox').hidden = !des;
  $('pasteDisabled').checked = !!(S.project && S.project.options.pasteDisabled);
  if (!des) return;
  const list = $('partList');
  list.innerHTML = '';
  const shown = shownParts(des);
  const run = runningRef(d.id);
  for (const p of shown) {
    const on = partOn(d, p);
    const cb = el('input', { type: 'checkbox', checked: on });
    cb.onchange = () => {
      setPart(d, p, cb.checked);
      saveProject();
      renderParts();
      renderDesignList();
      draw();
    };
    list.append(
      el(
        'div',
        { class: 'item' + (on ? '' : ' dis') + (des.parts.indexOf(p) === S.hover || p.ref === run ? ' hl' : ''), onmouseenter: () => ((S.hover = des.parts.indexOf(p)), draw()), onmouseleave: () => ((S.hover = -1), draw()) },
        cb,
        el('span', { class: 'ref', text: p.ref }),
        el('span', { class: 'val', title: `${p.value} ${p.footprint}`, text: p.value }),
        el('span', { class: 'pn', text: p.pn || '-' }),
        p.warnings.length ? el('span', { class: 'w', title: p.warnings.join('\n'), text: '⚠' }) : null,
      ),
    );
  }
  const top = des.parts.filter((p) => p.side === 'top');
  $('partCount').textContent = `${top.filter((p) => partOn(d, p)).length} of ${top.length} on`;
}
$('partFilter').oninput = renderParts;
const setShown = (on) => {
  const d = projDesign(S.selDesign);
  const des = d && S.designs[d.id];
  if (!des) return;
  for (const p of shownParts(des)) setPart(d, p, on);
  saveProject();
  renderBoardTab();
};
$('allOn').onclick = () => setShown(true);
$('allOff').onclick = () => setShown(false);
$('pasteDisabled').onchange = () => {
  S.project.options.pasteDisabled = $('pasteDisabled').checked;
  saveProject();
};

// bed (boards on the machine)
function renderBed() {
  const box = $('bedList');
  box.innerHTML = '';
  if (!S.project) return;
  S.project.boards.forEach((b, i) => {
    const num = (key, label, step = 0.1) => {
      const inp = el('input', { type: 'number', step, value: b[key] });
      inp.onchange = () => ((b[key] = +inp.value), saveProject());
      return el('label', {}, label, inp);
    };
    const name = el('input', { value: b.name || '' });
    name.onchange = () => ((b.name = name.value), saveProject());
    const des = el('select', {}, S.project.designs.map((d) => el('option', { value: d.id, text: d.name, selected: d.id === b.design })));
    des.onchange = () => {
      b.design = des.value;
      b.fiducials = [];
      S.selDesign = b.design;
      saveProject();
      renderBoardTab();
    };
    const loc = el('select', {}, [['fiducials', 'fiducials (camera, automatic)'], ['corners', 'corner photos (Pi display)'], ['none', 'none (fixed position)']].map(([v, t]) => el('option', { value: v, text: t, selected: v === (b.locate || 'fiducials') })));
    loc.onchange = () => ((b.locate = loc.value), saveProject(), renderBed(), draw());
    const fidText = b.locate === 'fiducials' ? `Fiducials: ${(b.fiducials || []).map((f) => `(${f[0]}, ${f[1]})`).join(' ') || 'none chosen - click marks on the board view'}` : '';
    box.append(
      el(
        'div',
        { class: 'bed' + (i === S.selBoard ? ' sel' : ''), onclick: (e) => { if (S.selBoard !== i) { S.selBoard = i; if (b.design !== S.selDesign) { S.selDesign = b.design; S.view = null; } renderBoardTab(); } } },
        el(
          'div',
          { class: 'row' },
          el('b', { text: `${i + 1}.` }),
          name,
          el('button', { class: 'small ghost', title: 'Earlier', text: '↑', onclick: (e) => (e.stopPropagation(), moveBoard(i, -1)) }),
          el('button', { class: 'small ghost', title: 'Later', text: '↓', onclick: (e) => (e.stopPropagation(), moveBoard(i, 1)) }),
          el('button', { class: 'small ghost', title: 'Remove', text: '✕', onclick: (e) => { e.stopPropagation(); S.project.boards.splice(i, 1); S.selBoard = Math.min(S.selBoard, S.project.boards.length - 1); saveProject(); renderBoardTab(); } }),
        ),
        el('div', { class: 'grid' }, el('label', {}, 'Design', des), el('label', {}, 'Find board', loc), num('x', 'X (mm)'), num('y', 'Y (mm)')),
        el('div', { class: 'fids', text: fidText }),
      ),
    );
  });
  if (!S.project.boards.length) box.append(el('div', { class: 'muted small', text: 'No board yet.' }));
}
function moveBoard(i, dir) {
  const b = S.project.boards;
  const j = i + dir;
  if (j < 0 || j >= b.length) return;
  [b[i], b[j]] = [b[j], b[i]];
  S.selBoard = j;
  saveProject();
  renderBed();
}
$('addBoard').onclick = () => {
  const last = S.project.boards[S.project.boards.length - 1];
  const design = S.selDesign || (S.project.designs[0] && S.project.designs[0].id);
  if (!design) return alert('Add a design first.');
  const des = S.designs[design];
  const nb = last ? { ...last, fiducials: [...(last.fiducials || [])], name: `Board ${S.project.boards.length + 1}`, x: +(last.x + (des ? des.width + 5 : 60)).toFixed(1) } : { design, name: 'Board 1', x: 20, y: 30, locate: 'fiducials', fiducials: [] };
  if (last && last.design !== design) (nb.design = design), (nb.fiducials = []);
  S.project.boards.push(nb);
  S.selBoard = S.project.boards.length - 1;
  saveProject();
  renderBoardTab();
};

// part numbers: rotation + nozzle
function renderPns() {
  const box = $('pnList');
  box.innerHTML = '';
  if (!S.project || !S.settings) return;
  const pns = new Map();
  for (const d of S.project.designs) {
    const des = S.designs[d.id];
    if (!des) continue;
    for (const p of des.parts) if (p.pn && p.side === 'top' && partOn(d, p)) pns.set(p.pn, (pns.get(p.pn) || []).concat(p.ref));
  }
  for (const [pn, refs] of [...pns].sort()) {
    const rot = el('input', { type: 'number', step: 90, value: S.settings.rotation[pn] || 0, title: 'Rotation correction (degrees)' });
    rot.onchange = () => {
      if (+rot.value) S.settings.rotation[pn] = +rot.value;
      else delete S.settings.rotation[pn];
      saveSettingsQuiet();
    };
    const noz = el('input', { class: 'noz', value: S.settings.nozzle[pn] || '', placeholder: 'nozzle', title: 'Nozzle name or rack slot (empty = job default)' });
    noz.onchange = () => {
      if (noz.value.trim()) S.settings.nozzle[pn] = noz.value.trim();
      else delete S.settings.nozzle[pn];
      saveSettingsQuiet();
    };
    box.append(el('div', { class: 'item' }, el('span', { class: 'pn', title: refs.join(', '), text: `${pn} (${refs.length})` }), el('span', { class: 'muted', text: '↻' }), rot, noz));
  }
  if (!pns.size) box.append(el('div', { class: 'muted small', text: 'No parts switched on.' }));
}
async function saveSettingsQuiet() {
  S.settings = await api('PUT', '/api/settings', { rotation: S.settings.rotation, nozzle: S.settings.nozzle });
}

// .pap
$('genBtn').onclick = async () => {
  if (!S.p) return;
  clearTimeout(saveTimer);
  await api('PUT', '/api/project?' + pq(), { designs: S.project.designs, boards: S.project.boards, options: S.project.options, lastUpload: S.project.lastUpload });
  const g = await api('POST', '/api/generate?' + pq());
  $('papTitle').textContent = `${g.name}.pap  -  ${g.stats.boards || 0} boards, ${g.stats.parts || 0} parts, ${g.stats.dots || 0} dots, ${g.stats.feeders || 0} feeders`;
  $('papWarn').textContent = g.warnings.join('\n');
  $('papText').textContent = g.text;
  $('papDlg').showModal();
};
$('papClose').onclick = () => $('papDlg').close();

async function uploadJob(run) {
  if (!S.p) return;
  const msg = $('jobMsg');
  msg.textContent = 'Uploading ...';
  try {
    clearTimeout(saveTimer);
    await api('PUT', '/api/project?' + pq(), { designs: S.project.designs, boards: S.project.boards, options: S.project.options, lastUpload: S.project.lastUpload });
    const r = await api('POST', '/api/upload?' + pq());
    S.project.lastUpload = r.path;
    saveProject();
    const problems = (r.check.records || []).filter((x) => x.type === 'problem').map((x) => `line ${x.f.line}: ${x.f.text}`);
    msg.innerHTML = '';
    msg.append(el('div', { text: `Saved on the Pi as ${r.path} (${r.stats.parts} parts).` }));
    if (r.warnings.length) msg.append(el('div', { class: 'warn', text: r.warnings.join('\n') }));
    if (!r.check.ok || problems.length) {
      msg.append(el('div', { class: 'warn', text: 'Pi check: ' + (problems.join('\n') || r.check.error) }));
      return;
    }
    msg.append(el('div', { class: 'muted', text: 'Pi check: ok' }));
    await loadJobList(r.path);
    if (run) {
      const rr = await startJob(r.path);
      if (rr) document.querySelector('nav button[data-tab=machine]').click();
    }
  } catch (e) {
    msg.textContent = 'Upload failed: ' + e.message;
  }
}
$('uploadBtn').onclick = () => uploadJob(false);
$('runBtn').onclick = () => uploadJob(true);

async function startJob(path) {
  let r = await piCmd(`RUN ${path}`);
  if (!r.ok && /home/i.test(r.error)) {
    if (!confirm('The machine is not homed. Home now and then start?')) return false;
    const h = await piCmd('HOME', 120000);
    if (!h.ok) return alert('Home failed: ' + h.error), false;
    r = await piCmd(`RUN ${path}`);
  }
  if (!r.ok) alert('Not started: ' + r.error);
  return r.ok;
}

// ---------------------------------------------------------------- board view (canvas)
const cv = $('boardCanvas');
const ctx = cv.getContext('2d');
function fitView(des) {
  const w = cv.clientWidth, h = cv.clientHeight;
  const bw = Math.max(des.width, 1), bh = Math.max(des.height, 1);
  const s = Math.min((w - 40) / bw, (h - 60) / bh);
  S.view = { s, ox: (w - bw * s) / 2, oy: (h - bh * s) / 2 + bh * s };
}
const toScr = (x, y) => [S.view.ox + x * S.view.s, S.view.oy - y * S.view.s];
const toBoard = (sx, sy) => [(sx - S.view.ox) / S.view.s, (S.view.oy - sy) / S.view.s];

function runningRef(designId) {
  // "R5/2" -> board 2's design, ref R5 (only while this project's uploaded job runs)
  const j = S.job;
  if (!S.project || !j.part || !j.state || !/running|paused|message|locate/.test(j.state)) return '';
  if (S.project.lastUpload && j.file && j.file !== S.project.lastUpload) return '';
  const m = /^(.*?)(?:\/(\d+))?$/.exec(j.part);
  const k = m[2] ? +m[2] : 1;
  const b = S.project.boards[k - 1];
  if (!b || b.design !== designId) return '';
  return m[1];
}

function draw() {
  const dpr = window.devicePixelRatio || 1;
  const w = cv.clientWidth, h = cv.clientHeight;
  if (!w || !h) return;
  if (cv.width !== w * dpr || cv.height !== h * dpr) {
    cv.width = w * dpr;
    cv.height = h * dpr;
  }
  ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
  ctx.clearRect(0, 0, w, h);
  const d = projDesign(S.selDesign);
  const des = d && S.designs[d.id];
  $('emptyHint').style.display = des && (des.pads.length || des.parts.length) ? 'none' : 'flex';
  $('emptyHint').textContent = !S.project ? 'Create a project first (+ Project).' : !d ? 'Add a design (+ Design).' : 'Drop the Gerber files (or zip), the BOM and the PnP file.';
  if (!des) return;
  if (!S.view) fitView(des);
  const s = S.view.s;
  // board area
  ctx.fillStyle = '#16301f';
  const [bx, by] = toScr(0, des.height);
  ctx.fillRect(bx, by, des.width * s, des.height * s);
  // copper flashes (faint)
  ctx.fillStyle = '#2b4a33';
  for (const c of des.copper) {
    const [x, y] = toScr(c[0] - c[2] / 2, c[1] + c[3] / 2);
    ctx.fillRect(x, y, Math.max(1, c[2] * s), Math.max(1, c[3] * s));
  }
  // outline
  ctx.strokeStyle = '#d8c26a';
  ctx.lineWidth = 1.2;
  ctx.beginPath();
  for (const o of des.outline) {
    const [x1, y1] = toScr(o[0], o[1]);
    const [x2, y2] = toScr(o[2], o[3]);
    ctx.moveTo(x1, y1);
    ctx.lineTo(x2, y2);
  }
  ctx.stroke();
  // pads
  const run = runningRef(d.id);
  const pasteDis = S.project.options.pasteDisabled;
  for (const pd of des.pads) {
    const p = pd.part >= 0 ? des.parts[pd.part] : null;
    const on = p && partOn(d, p);
    ctx.fillStyle = p && p.ref === run ? '#c86bff' : on ? '#e8a33d' : p ? (pasteDis ? '#8a7350' : '#5b6470') : pasteDis ? '#6a6050' : '#3a3f46';
    const [x, y] = toScr(pd.x - pd.w / 2, pd.y + pd.h / 2);
    ctx.fillRect(x, y, Math.max(1.5, pd.w * s), Math.max(1.5, pd.h * s));
  }
  // parts: box around pads (or a cross), label
  ctx.font = `${Math.max(9, Math.min(14, s * 0.9))}px system-ui`;
  ctx.textAlign = 'center';
  ctx.textBaseline = 'middle';
  des.parts.forEach((p, i) => {
    if (p.side !== 'top') return;
    const bb = partBox(des, p);
    const [x0, y0] = toScr(bb.x0, bb.y1);
    const [x1, y1] = toScr(bb.x1, bb.y0);
    const on = partOn(d, p);
    const isRun = p.ref === run;
    ctx.strokeStyle = isRun ? '#c86bff' : i === S.hover ? '#ffffff' : on ? '#e8a33d88' : '#5b647088';
    ctx.lineWidth = isRun || i === S.hover ? 2 : 1;
    ctx.strokeRect(x0, y0, x1 - x0, y1 - y0);
    if (p.warnings.some((w) => /pads|no pads/.test(w))) {
      ctx.fillStyle = '#f0c36b';
      ctx.fillText('⚠', x1, y0);
    }
    if (s > 6 || i === S.hover || isRun) {
      ctx.fillStyle = on ? '#fff' : '#8b95a3';
      ctx.fillText(p.ref, (x0 + x1) / 2, (y0 + y1) / 2);
    }
  });
  // fiducials
  const b = S.project.boards[S.selBoard];
  const chosen = b && b.design === d.id && b.locate === 'fiducials' ? b.fiducials || [] : [];
  for (const f of des.fiducials) {
    const [x, y] = toScr(f.x, f.y);
    const sel = chosen.some((c) => Math.abs(c[0] - f.x) < 0.01 && Math.abs(c[1] - f.y) < 0.01);
    ctx.strokeStyle = sel ? '#4fbf7a' : '#4fbf7a66';
    ctx.lineWidth = sel ? 2.5 : 1;
    ctx.beginPath();
    ctx.arc(x, y, Math.max(6, (f.d || 1) * s), 0, Math.PI * 2);
    ctx.stroke();
    if (sel) {
      ctx.fillStyle = '#4fbf7a';
      ctx.fillText(String(chosen.findIndex((c) => Math.abs(c[0] - f.x) < 0.01 && Math.abs(c[1] - f.y) < 0.01) + 1), x, y - Math.max(10, (f.d || 1) * s) - 4);
    }
  }
  // selection rectangle
  if (drag && drag.rect) {
    ctx.strokeStyle = '#4aa3df';
    ctx.setLineDash([4, 3]);
    ctx.strokeRect(drag.x0, drag.y0, drag.x - drag.x0, drag.y - drag.y0);
    ctx.setLineDash([]);
  }
}
function partBox(des, p) {
  if (!p.pads.length) return { x0: p.x - 0.5, y0: p.y - 0.5, x1: p.x + 0.5, y1: p.y + 0.5 };
  let x0 = Infinity, y0 = Infinity, x1 = -Infinity, y1 = -Infinity;
  for (const i of p.pads) {
    const q = des.pads[i];
    x0 = Math.min(x0, q.x - q.w / 2);
    x1 = Math.max(x1, q.x + q.w / 2);
    y0 = Math.min(y0, q.y - q.h / 2);
    y1 = Math.max(y1, q.y + q.h / 2);
  }
  return { x0: x0 - 0.15, y0: y0 - 0.15, x1: x1 + 0.15, y1: y1 + 0.15 };
}
function hitPart(des, bx, by) {
  let best = -1, bd = Infinity;
  des.parts.forEach((p, i) => {
    if (p.side !== 'top') return;
    const bb = partBox(des, p);
    if (bx >= bb.x0 && bx <= bb.x1 && by >= bb.y0 && by <= bb.y1) {
      const a = (bb.x1 - bb.x0) * (bb.y1 - bb.y0);
      if (a < bd) (bd = a), (best = i);
    }
  });
  return best;
}
function hitFiducial(des, sx, sy) {
  return des.fiducials.findIndex((f) => {
    const [x, y] = toScr(f.x, f.y);
    return Math.hypot(x - sx, y - sy) <= Math.max(8, (f.d || 1) * S.view.s + 3);
  });
}

let drag = null;
cv.addEventListener('mousedown', (e) => {
  const d = projDesign(S.selDesign);
  if (!d || !S.designs[d.id] || !S.view) return;
  drag = { x0: e.offsetX, y0: e.offsetY, x: e.offsetX, y: e.offsetY, moved: false, rect: e.shiftKey, vox: S.view.ox, voy: S.view.oy };
});
window.addEventListener('mousemove', (e) => {
  const d = projDesign(S.selDesign);
  const des = d && S.designs[d.id];
  if (!des || !S.view) return;
  const r = cv.getBoundingClientRect();
  const sx = e.clientX - r.left, sy = e.clientY - r.top;
  if (drag) {
    drag.x = sx;
    drag.y = sy;
    if (Math.abs(sx - drag.x0) + Math.abs(sy - drag.y0) > 4) drag.moved = true;
    if (!drag.rect && drag.moved) {
      S.view.ox = drag.vox + sx - drag.x0;
      S.view.oy = drag.voy + sy - drag.y0;
    }
    draw();
    return;
  }
  if (e.target !== cv) return;
  const [bx, by] = toBoard(sx, sy);
  const i = hitPart(des, bx, by);
  const tip = $('tip');
  if (i !== S.hover) {
    S.hover = i;
    draw();
  }
  const fi = hitFiducial(des, sx, sy);
  if (i >= 0 || fi >= 0) {
    if (i >= 0) {
      const p = des.parts[i];
      tip.textContent = `${p.ref}  ${p.value}\n${p.footprint}\npart number: ${p.pn || '-'}\nat ${p.x.toFixed(2)}, ${p.y.toFixed(2)}  rot ${p.rot}°  ${p.pads.length} pads${p.warnings.length ? '\n⚠ ' + p.warnings.join('\n⚠ ') : ''}`;
    } else {
      const f = des.fiducials[fi];
      tip.textContent = `fiducial ${f.ref || ''} at ${f.x}, ${f.y}\nclick: use for the selected board`;
    }
    tip.style.left = sx + 14 + 'px';
    tip.style.top = sy + 14 + 'px';
    tip.hidden = false;
  } else tip.hidden = true;
});
window.addEventListener('mouseup', (e) => {
  if (!drag) return;
  const dd = drag;
  drag = null;
  const d = projDesign(S.selDesign);
  const des = d && S.designs[d.id];
  if (!des) return;
  if (dd.rect && dd.moved) {
    const [ax, ay] = toBoard(Math.min(dd.x0, dd.x), Math.max(dd.y0, dd.y));
    const [bx2, by2] = toBoard(Math.max(dd.x0, dd.x), Math.min(dd.y0, dd.y));
    const inside = des.parts.filter((p) => p.side === 'top' && p.x >= ax && p.x <= bx2 && p.y >= ay && p.y <= by2);
    if (inside.length) {
      const on = !inside.every((p) => partOn(d, p));
      for (const p of inside) setPart(d, p, on);
      saveProject();
    }
    renderBoardTab();
    return;
  }
  if (dd.moved) return draw();
  // click: fiducial first (for the selected bed board), then part
  const fi = hitFiducial(des, dd.x0, dd.y0);
  const b = S.project.boards[S.selBoard];
  if (fi >= 0 && b && b.design === d.id && b.locate === 'fiducials') {
    const f = des.fiducials[fi];
    b.fiducials = b.fiducials || [];
    const k = b.fiducials.findIndex((c) => Math.abs(c[0] - f.x) < 0.01 && Math.abs(c[1] - f.y) < 0.01);
    if (k >= 0) b.fiducials.splice(k, 1);
    else if (b.fiducials.length < 3) b.fiducials.push([f.x, f.y]);
    else alert('At most 3 fiducials.');
    saveProject();
    renderBed();
    draw();
    return;
  }
  const [bx, by] = toBoard(dd.x0, dd.y0);
  const i = hitPart(des, bx, by);
  if (i >= 0) {
    const p = des.parts[i];
    setPart(d, p, !partOn(d, p));
    saveProject();
    renderParts();
    renderDesignList();
    renderPns();
    draw();
  }
});
cv.addEventListener(
  'wheel',
  (e) => {
    if (!S.view) return;
    e.preventDefault();
    const k = e.deltaY < 0 ? 1.2 : 1 / 1.2;
    const [bx, by] = toBoard(e.offsetX, e.offsetY);
    S.view.s *= k;
    S.view.ox = e.offsetX - bx * S.view.s;
    S.view.oy = e.offsetY + by * S.view.s;
    draw();
  },
  { passive: false },
);
cv.addEventListener('dblclick', () => ((S.view = null), draw()));
window.addEventListener('resize', () => draw());

// ---------------------------------------------------------------- machine tab
const JOB_FIELDS = [['state', 'State'], ['name', 'Job'], ['file', 'File'], ['part', 'Part'], ['feeder', 'Feeder'], ['phase', 'Phase'], ['next', 'Next'], ['line', 'Line'], ['elapsed', 'Elapsed (s)'], ['remaining', 'Left (s)'], ['error', 'Error']];
const STATUS_FIELDS = [['state', 'State'], ['x', 'X'], ['y', 'Y'], ['z', 'Seesaw Z'], ['rot', 'Nozzle °'], ['e1', 'Feeder carriage'], ['homed', 'Homed'], ['busy', 'Busy'], ['pump', 'Pump'], ['valve', 'Valve'], ['alarm', 'Alarm']];
function kv(box, fields, f) {
  box.innerHTML = '';
  for (const [k, label] of fields) if (f[k] !== undefined && f[k] !== '') box.append(el('b', { text: label }), el('span', { text: f[k] }));
}
function renderStatus() {
  kv($('statusGrid'), STATUS_FIELDS, S.status);
}
function renderJob() {
  const j = S.job;
  kv($('jobGrid'), JOB_FIELDS, { ...j, part: j.part ? `${j.part}  (${j.done || 0}/${j.total || 0}${+j.skipped ? `, ${j.skipped} skipped` : ''})` : '' });
  $('jobBar').style.width = (+j.percent || 0) + '%';
  const m = $('jobMessage');
  m.hidden = !(j.state === 'message' || j.state === 'locate');
  m.textContent = j.state === 'locate' ? 'The job waits for the board corners: take the corner photos on the Pi display (Find the board).' : j.message ? `Message: ${j.message}  (press Continue)` : '';
  if (j.file && j.file !== S.lines.file) loadLines(j.file);
  markLine();
  const runKey = `${j.state}|${j.part}`;
  if (runKey !== S.lastRunKey) {
    S.lastRunKey = runKey;
    if (tabOn('board')) {
      renderParts();
      draw();
    }
  }
}
async function loadLines(file) {
  S.lines = { file, rows: [] };
  $('linesFile').textContent = file;
  try {
    const r = await api('POST', '/api/pi/cmd', { line: `CAT ${file}` });
    if (!r.ok) throw new Error(r.error);
    S.lines.rows = r.records.filter((x) => x.type === '|').map((x) => x.text);
  } catch (e) {
    S.lines.rows = [`(can't read ${file}: ${e.message})`];
  }
  const box = $('lines');
  box.innerHTML = '';
  S.lines.rows.forEach((t, i) => {
    const s = t.trim();
    box.append(el('div', { class: 'ln' + (s.startsWith('[') ? ' sec' : s.startsWith('#') ? ' cmt' : '') }, el('i', { text: i + 1 }), t || ' '));
  });
  S.lines.cur = 0;
  markLine();
}
function markLine() {
  const box = $('lines');
  const active = /running|paused|message|locate/.test(S.job.state || '');
  const n = active && S.job.file === S.lines.file ? +S.job.line || 0 : 0;
  if (n === S.lines.cur) return;
  const prev = box.children[S.lines.cur - 1];
  if (prev) prev.classList.remove('cur');
  S.lines.cur = n;
  const cur = box.children[n - 1];
  if (cur) {
    cur.classList.add('cur');
    if ($('follow').checked) cur.scrollIntoView({ block: 'center' });
  }
}

async function loadJobList(select) {
  const sel = $('jobFile');
  const files = [];
  const walk = async (dir, depth) => {
    const r = await api('POST', '/api/pi/cmd', { line: `LS -p ${dir}` });
    if (!r.ok) return;
    for (const x of r.records) {
      if (x.type === 'file') files.push(`${dir}/${x.f.name}`.replace('//', '/'));
      else if (x.type === 'dir' && depth < 3) await walk(`${dir}/${x.f.name}`, depth + 1);
    }
  };
  try {
    await walk('/jobs', 0);
  } catch {
    /* not connected */
  }
  const keep = select || sel.value || (S.project && S.project.lastUpload);
  sel.innerHTML = '';
  for (const f of files) sel.append(el('option', { value: f, text: f }));
  if (keep && files.includes(keep)) sel.value = keep;
}
$('refreshJobs').onclick = () => loadJobList();
$('runFile').onclick = () => $('jobFile').value && startJob($('jobFile').value);
$('stopBtn').onclick = () => confirm('Stop the job? It parks the machine and turns the pump off.') && piCmd('STOP');
for (const b of document.querySelectorAll('[data-cmd]')) b.onclick = () => piCmd(b.dataset.cmd, b.dataset.cmd === 'HOME' ? 120000 : 30000);
$('cmdForm').onsubmit = (e) => {
  e.preventDefault();
  const v = $('cmdInput').value.trim();
  if (v) piCmd(v, 120000);
  $('cmdInput').value = '';
};

// cameras: one frame per request, the next when one arrived
const camState = { top: false, bottom: false };
function camLoop() {
  for (const cam of ['top', 'bottom']) {
    if (camState[cam] || !$('camOn').checked || !tabOn('machine') || !S.pi.connected) continue;
    camState[cam] = true;
    const img = $(cam === 'top' ? 'camTop' : 'camBottom');
    const next = (ms) =>
      setTimeout(() => {
        camState[cam] = false;
        camLoop();
      }, ms);
    img.onload = () => next(150);
    img.onerror = () => next(2000);
    img.src = `/api/pi/cam?cam=${cam}&t=${Date.now()}`;
  }
}
$('camOn').onchange = () => {
  localStorage.setItem('planner.cam', $('camOn').checked ? '1' : '0');
  camLoop();
};
$('camOn').checked = localStorage.getItem('planner.cam') === '1';

// events from the Pi
function connectEvents() {
  const es = new EventSource('/api/pi/events');
  es.addEventListener('state', (e) => {
    S.pi = JSON.parse(e.data);
    const p = $('piState');
    p.textContent = S.pi.connected ? `Pi: ${S.pi.host}` : `Pi: ${S.pi.error || 'not connected'}`;
    p.className = 'pill ' + (S.pi.connected ? 'ok' : 'bad');
    if (S.pi.connected) {
      piQuiet('JOB').then((r) => r.ok && r.records[0] && ((S.job = r.records[0].f), renderJob()));
      piQuiet('STATUS').then((r) => r.ok && r.records[0] && ((S.status = r.records[0].f), renderStatus()));
      camLoop();
    }
  });
  es.addEventListener('ev', (e) => {
    const ev = JSON.parse(e.data);
    if (ev.type === 'status') {
      S.status = ev.f;
      renderStatus();
    } else if (ev.type === 'job') {
      S.job = ev.f;
      renderJob();
    } else {
      log(`!${ev.type} ${Object.entries(ev.f || {}).map(([k, v]) => `${k}=${typeof v === 'object' ? JSON.stringify(v) : v}`).join(' ')}`, ev.type === 'alarm' ? 'err' : 'ev');
      if (ev.type === 'message') {
        S.job.state = 'message';
        S.job.message = ev.f.text;
        renderJob();
      }
      if (ev.type === 'scan' && tabOn('feeders') && /found|done/.test(ev.f.state || Object.keys(ev.f).join(' '))) loadFeeders();
    }
  });
}
const piQuiet = (line) => api('POST', '/api/pi/cmd', { line }).catch(() => ({ ok: false }));

// ---------------------------------------------------------------- feeders tab
async function loadFeeders() {
  const rows = $('feederRows');
  const r = await piQuiet('FEEDERS');
  if (!r.ok) {
    rows.innerHTML = '';
    rows.append(el('tr', {}, el('td', { colspan: 10, class: 'muted', text: 'Not connected to the Pi: ' + (r.error || S.pi.error || '') })));
    renderMissing();
    return;
  }
  S.feeders = r.records.filter((x) => x.type === 'feeder').map((x) => x.f);
  rows.innerHTML = '';
  for (const f of S.feeders) {
    const field = (key, cls = '') => {
      const inp = el('input', { value: f[key] || '', class: cls });
      inp.onchange = async () => {
        const v = inp.value.trim();
        const q = /[\s"=]/.test(v) || v === '' ? `"${v.replace(/"/g, "'")}"` : v;
        const res = await piCmd(`FEEDER SET ${f.num} ${key}=${q}`);
        if (!res.ok) alert(res.error);
        loadFeeders();
      };
      return el('td', {}, inp);
    };
    const btn = (text, line, title, confirmText) =>
      el('button', {
        class: 'small',
        text,
        title,
        onclick: async () => {
          if (confirmText && !confirm(confirmText)) return;
          const res = await piCmd(line, 60000);
          if (!res.ok) alert(res.error);
          loadFeeders();
        },
      });
    const pocketsRow = el('tr', { class: 'pockets', hidden: true }, el('td', { colspan: 10 }));
    const tr = el(
      'tr',
      {},
      el('td', { text: f.num }),
      field('name'),
      field('part'),
      field('pos', 'n'),
      field('teeth', 'n'),
      field('advance', 'n'),
      field('next', 'n'),
      el('td', {}, el('button', { class: 'small ghost', text: `${f.pockets || 0} ▾`, title: 'Show pockets', onclick: () => togglePockets(f, pocketsRow) })),
      field('tag', 'n'),
      el(
        'td',
        { class: 'acts' },
        btn('Goto', `FEEDER GOTO ${f.num}`, 'Feeder carriage to this feeder'),
        btn('Advance', `FEEDER ADVANCE ${f.num}`, 'Test advance'),
        btn('Reset', `FEEDER RESET ${f.num}`, 'Next pocket = 1'),
        btn('QR', `FEEDER QR ${f.num}`, 'Read the QR code with the top camera'),
        btn('✕', `FEEDER DELETE ${f.num}`, 'Delete feeder', `Delete feeder ${f.num} (${f.name})?`),
      ),
    );
    rows.append(tr, pocketsRow);
  }
  if (!S.feeders.length) rows.append(el('tr', {}, el('td', { colspan: 10, class: 'muted', text: 'No feeders yet.' })));
  renderMissing();
}
async function togglePockets(f, row) {
  row.hidden = !row.hidden;
  if (row.hidden) return;
  const td = row.firstChild;
  td.innerHTML = 'Loading ...';
  const r = await piQuiet(`FEEDER ${f.num}`);
  td.innerHTML = '';
  const pockets = (r.records || []).filter((x) => x.type === 'pocket').map((x) => x.f);
  const tbl = el('table', { class: 'feeders' }, el('tr', {}, el('th', { text: 'Pocket' }), el('th', { text: 'X' }), el('th', { text: 'Y' }), el('th', {})));
  for (const p of pockets) {
    const x = el('input', { class: 'n', value: p.x }), y = el('input', { class: 'n', value: p.y });
    const save = async () => {
      const res = await piCmd(`POCKET ${f.num} SET ${p.i} x=${+x.value} y=${+y.value}`);
      if (!res.ok) alert(res.error);
    };
    x.onchange = y.onchange = save;
    tbl.append(
      el(
        'tr',
        {},
        el('td', { text: p.i }),
        el('td', {}, x),
        el('td', {}, y),
        el(
          'td',
          { class: 'acts' },
          el('button', { class: 'small', text: 'Goto', onclick: () => piCmd(`POCKET ${f.num} GOTO ${p.i}`, 60000) }),
          el('button', { class: 'small', text: 'Set here', title: 'Current nozzle X / Y', onclick: async () => (await piCmd(`POCKET ${f.num} SET ${p.i} HERE`), (row.hidden = true), togglePockets(f, row)) }),
          el('button', { class: 'small', text: '✕', onclick: async () => (await piCmd(`POCKET ${f.num} DELETE ${p.i}`), (row.hidden = true), togglePockets(f, row), loadFeeders()) }),
        ),
      ),
    );
  }
  const nx = el('input', { class: 'n', placeholder: 'x' }), ny = el('input', { class: 'n', placeholder: 'y' });
  tbl.append(
    el(
      'tr',
      {},
      el('td', { text: 'new' }),
      el('td', {}, nx),
      el('td', {}, ny),
      el(
        'td',
        { class: 'acts' },
        el('button', { class: 'small', text: 'Add', onclick: async () => (await piCmd(`POCKET ${f.num} ADD x=${+nx.value} y=${+ny.value}`), (row.hidden = true), togglePockets(f, row)) }),
        el('button', { class: 'small', text: 'Add here', title: 'At the current nozzle X / Y', onclick: async () => (await piCmd(`POCKET ${f.num} ADD HERE`), (row.hidden = true), togglePockets(f, row)) }),
      ),
    ),
  );
  td.append(tbl);
}
function projectPns() {
  const pns = new Map();
  if (!S.project) return pns;
  for (const d of S.project.designs) {
    const des = S.designs[d.id];
    if (!des) continue;
    for (const p of des.parts) if (p.pn && p.side === 'top' && partOn(d, p) && !pns.has(p.pn)) pns.set(p.pn, `${p.value} ${p.footprint.replace(/^.*:/, '')}`.trim());
  }
  return pns;
}
function renderMissing() {
  const box = $('missing');
  box.innerHTML = '';
  const have = new Set(S.feeders.map((f) => String(f.part || '').toLowerCase()).concat(S.feeders.map((f) => String(f.name || '').toLowerCase())));
  const missing = [...projectPns()].filter(([pn]) => !have.has(pn.toLowerCase()));
  if (!missing.length) return;
  box.append(el('span', { class: 'warn', text: `No feeder yet for ${missing.length} part number(s) of project "${S.p}": ` }));
  for (const [pn, desc] of missing)
    box.append(
      el(
        'span',
        { class: 'chip', title: desc },
        `${pn} · ${desc.slice(0, 30)}`,
        el('button', {
          class: 'small',
          text: '+ feeder',
          onclick: async () => {
            const r = await piCmd('FEEDER ADD');
            const rec = r.records && r.records.find((x) => x.type === 'feeder');
            if (!r.ok || !rec) return alert(r.error || 'no feeder number');
            const name = desc.slice(0, 30).replace(/"/g, "'") || pn;
            await piCmd(`FEEDER SET ${rec.f.num} part=${pn}`);
            await piCmd(`FEEDER SET ${rec.f.num} name="${name}"`);
            loadFeeders();
          },
        }),
      ),
    );
}
$('reloadFeeders').onclick = loadFeeders;
$('addFeeder').onclick = async () => {
  const r = await piCmd('FEEDER ADD');
  if (!r.ok) alert(r.error);
  loadFeeders();
};
$('scanFeeders').onclick = async () => {
  if (!confirm('Auto detect drives the feeder carriage along the rail. Start?')) return;
  const r = await piCmd('SCAN');
  if (!r.ok) alert(r.error);
};

// ---------------------------------------------------------------- settings tab
const SFIELDS = ['pasteAmount', 'refArea', 'thickness', 'pasteHeight', 'placeHeight', 'safeHeight', 'speed', 'prepare', 'park'];
function renderSettings() {
  const s = S.settings;
  $('s_host').value = s.pi.host;
  $('s_port').value = s.pi.port;
  $('s_password').value = s.pi.password;
  for (const k of SFIELDS) $('s_' + k).value = s.job[k];
  $('s_maxPadDist').value = s.maxPadDist;
}
$('saveSettings').onclick = async () => {
  const job = { ...S.settings.job };
  for (const k of SFIELDS) job[k] = k === 'prepare' || k === 'park' ? $('s_' + k).value : +$('s_' + k).value;
  S.settings = await api('PUT', '/api/settings', {
    pi: { host: $('s_host').value.trim(), port: +$('s_port').value || 80, password: $('s_password').value },
    job,
    maxPadDist: +$('s_maxPadDist').value || 10,
  });
  $('settingsMsg').textContent = 'Saved.';
  setTimeout(() => ($('settingsMsg').textContent = ''), 2000);
  if (S.p) await openProject(S.p);
};

// ---------------------------------------------------------------- start
(async () => {
  S.settings = await api('GET', '/api/settings');
  renderSettings();
  connectEvents();
  await loadProjects();
})();
