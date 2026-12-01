'use strict';
// pap-planner: PC counterpart of the pick & place.  node server.js  ->  http://localhost:8780
// Imports Gerber + BOM + PnP, writes .pap jobs (several boards per job), uploads them to the Pi,
// and shows the machine (cameras, status, running job line) and its feeders through pap-web.
// Data: data/settings.json, data/projects/<project>/project.json + designs/<id>/<files>.
const http = require('node:http');
const fs = require('node:fs');
const path = require('node:path');
const { unzip } = require('./lib/zip');
const { buildDesign } = require('./lib/design');
const { generatePap } = require('./lib/pap');
const { PiLink } = require('./lib/pilink');

const ROOT = __dirname;
const DATA = process.env.PAP_PLANNER_DATA || path.join(ROOT, 'data');
const PUBLIC = path.join(ROOT, 'public');
const PORT = +(process.env.PAP_PLANNER_PORT || 8780);
const PROJECTS = path.join(DATA, 'projects');

const DEFAULT_SETTINGS = {
  pi: { host: '192.168.178.66', port: 80, password: '' },
  job: {
    pasteAmount: 0.5,
    refArea: 0.6,
    thickness: 1.6,
    pasteHeight: 0.3,
    placeHeight: 0,
    safeHeight: 5,
    speed: 0,
    prepare: 'HOME\nVACUUM_VALVE OFF\nVACUUM ON',
    park: 'HEAD 2\nVACUUM OFF\nVACUUM_VALVE OFF',
  },
  rotation: {},
  nozzle: {},
  maxPadDist: 10,
};

// ---- storage ----------------------------------------------------------------------------------
function readJson(file, fallback) {
  try {
    return JSON.parse(fs.readFileSync(file, 'utf8'));
  } catch {
    return fallback;
  }
}
function writeJson(file, v) {
  fs.mkdirSync(path.dirname(file), { recursive: true });
  const tmp = file + '.tmp';
  fs.writeFileSync(tmp, JSON.stringify(v, null, 2));
  fs.renameSync(tmp, file);
}
function loadSettings() {
  const s = readJson(path.join(DATA, 'settings.json'), {});
  return {
    ...DEFAULT_SETTINGS,
    ...s,
    pi: { ...DEFAULT_SETTINGS.pi, ...(s.pi || {}) },
    job: { ...DEFAULT_SETTINGS.job, ...(s.job || {}) },
    rotation: s.rotation || {},
    nozzle: s.nozzle || {},
  };
}
const safeName = (s) => String(s || '').replace(/[^\w\- .]/g, '_').replace(/^\.+/, '').trim().slice(0, 60);
function projectDir(p) {
  const n = safeName(p);
  if (!n) throw httpError(400, 'bad project name');
  return path.join(PROJECTS, n);
}
function loadProject(p) {
  const pr = readJson(path.join(projectDir(p), 'project.json'), null);
  if (!pr) throw httpError(404, 'no such project');
  pr.designs = pr.designs || [];
  pr.boards = pr.boards || [];
  pr.options = pr.options || { pasteDisabled: false };
  return pr;
}
function saveProject(p, pr) {
  writeJson(path.join(projectDir(p), 'project.json'), pr);
}
function designDir(p, id) {
  return path.join(projectDir(p), 'designs', safeName(id));
}

const designCache = new Map(); // key -> { stamp, design }
function getDesign(p, pr, id, settings) {
  const d = pr.designs.find((x) => x.id === id);
  if (!d) throw httpError(404, 'no such design');
  const dir = designDir(p, id);
  const files = [];
  let stamp = JSON.stringify(d.overrides || {}) + settings.maxPadDist;
  for (const name of fs.existsSync(dir) ? fs.readdirSync(dir).sort() : []) {
    const f = path.join(dir, name);
    const st = fs.statSync(f);
    if (!st.isFile()) continue;
    stamp += `|${name}:${st.size}:${st.mtimeMs}`;
    files.push({ name, data: fs.readFileSync(f) });
  }
  const key = `${p}/${id}`;
  const c = designCache.get(key);
  if (c && c.stamp === stamp) return c.design;
  const design = buildDesign(files, d.overrides || {}, { maxPadDist: settings.maxPadDist });
  design.id = id;
  design.name = d.name;
  designCache.set(key, { stamp, design });
  return design;
}

function httpError(code, msg) {
  const e = new Error(msg);
  e.code = code;
  return e;
}

// ---- Pi -------------------------------------------------------------------------------------------
const pi = new PiLink();
const sse = new Set();
const sseSend = (ev, data) => {
  const s = `event: ${ev}\ndata: ${JSON.stringify(data)}\n\n`;
  for (const res of sse) res.write(s);
};
pi.on('event', (e) => sseSend('ev', e));
pi.on('state', (s) => sseSend('state', s));

function generate(p) {
  const settings = loadSettings();
  const pr = loadProject(p);
  const designs = {};
  for (const d of pr.designs) {
    try {
      designs[d.id] = getDesign(p, pr, d.id, settings);
    } catch {
      /* missing files */
    }
  }
  pr.name = pr.name || p;
  return generatePap(pr, designs, settings);
}

// ---- HTTP -----------------------------------------------------------------------------------------
const TYPES = { '.html': 'text/html; charset=utf-8', '.js': 'text/javascript; charset=utf-8', '.css': 'text/css; charset=utf-8', '.svg': 'image/svg+xml', '.png': 'image/png', '.ico': 'image/x-icon' };

function send(res, code, body, type = 'application/json') {
  res.writeHead(code, { 'Content-Type': type, 'Cache-Control': 'no-store' });
  res.end(type === 'application/json' ? JSON.stringify(body) : body);
}
function readBody(req, max = 64 * 1024 * 1024) {
  return new Promise((resolve, reject) => {
    const parts = [];
    let n = 0;
    req.on('data', (d) => {
      n += d.length;
      if (n > max) {
        reject(httpError(413, 'too big'));
        req.destroy();
      } else parts.push(d);
    });
    req.on('end', () => resolve(Buffer.concat(parts)));
    req.on('error', reject);
  });
}
const readJsonBody = async (req) => {
  const b = await readBody(req, 8 * 1024 * 1024);
  try {
    return JSON.parse(b.toString('utf8') || '{}');
  } catch {
    throw httpError(400, 'bad JSON');
  }
};

async function route(req, res, url) {
  const q = Object.fromEntries(url.searchParams);
  const r = `${req.method} ${url.pathname}`;
  switch (r) {
    case 'GET /api/settings':
      return send(res, 200, loadSettings());
    case 'PUT /api/settings': {
      const s = await readJsonBody(req);
      const merged = { ...loadSettings(), ...s };
      writeJson(path.join(DATA, 'settings.json'), merged);
      pi.configure(merged.pi);
      designCache.clear();
      return send(res, 200, merged);
    }
    case 'GET /api/projects': {
      const list = fs.existsSync(PROJECTS)
        ? fs
            .readdirSync(PROJECTS)
            .filter((n) => fs.existsSync(path.join(PROJECTS, n, 'project.json')))
            .map((n) => ({ name: n, mtime: fs.statSync(path.join(PROJECTS, n, 'project.json')).mtimeMs }))
            .sort((a, b) => b.mtime - a.mtime)
        : [];
      return send(res, 200, list);
    }
    case 'POST /api/projects': {
      const { name } = await readJsonBody(req);
      const n = safeName(name);
      if (!n) throw httpError(400, 'name needed');
      if (fs.existsSync(path.join(PROJECTS, n, 'project.json'))) throw httpError(409, 'a project with this name exists');
      const pr = { name: n, designs: [], boards: [], options: { pasteDisabled: false } };
      saveProject(n, pr);
      return send(res, 200, pr);
    }
    case 'GET /api/project':
      return send(res, 200, loadProject(q.p));
    case 'PUT /api/project': {
      const old = loadProject(q.p);
      const pr = await readJsonBody(req);
      // design list and their files are changed by their own calls; keep ids and file lists consistent
      const ids = new Set(old.designs.map((d) => d.id));
      pr.designs = (pr.designs || []).filter((d) => ids.has(d.id));
      saveProject(q.p, { ...old, ...pr, name: old.name });
      return send(res, 200, loadProject(q.p));
    }
    case 'DELETE /api/project': {
      fs.rmSync(projectDir(q.p), { recursive: true, force: true });
      return send(res, 200, { ok: true });
    }
    case 'POST /api/design': {
      const pr = loadProject(q.p);
      const { name } = await readJsonBody(req);
      let id = safeName(name || 'board').replace(/\s+/g, '_').toLowerCase() || 'board';
      let k = 2;
      const base = id;
      while (pr.designs.some((d) => d.id === id)) id = `${base}_${k++}`;
      pr.designs.push({ id, name: name || id, overrides: {}, state: {} });
      fs.mkdirSync(designDir(q.p, id), { recursive: true });
      saveProject(q.p, pr);
      return send(res, 200, pr);
    }
    case 'DELETE /api/design': {
      const pr = loadProject(q.p);
      pr.designs = pr.designs.filter((d) => d.id !== q.d);
      pr.boards = pr.boards.filter((b) => b.design !== q.d);
      fs.rmSync(designDir(q.p, q.d), { recursive: true, force: true });
      saveProject(q.p, pr);
      return send(res, 200, pr);
    }
    case 'POST /api/design/file': {
      const pr = loadProject(q.p);
      if (!pr.designs.some((d) => d.id === q.d)) throw httpError(404, 'no such design');
      const dir = designDir(q.p, q.d);
      fs.mkdirSync(dir, { recursive: true });
      const body = await readBody(req);
      const name = path.basename(String(q.name || 'file'));
      const saved = [];
      // Unpack Gerber zips, but not Office files (.xlsx is a zip too)
      if (/\.zip$/i.test(name) || (body[0] === 0x50 && body[1] === 0x4b && !/\.(xlsx|xlsm|docx|ods)$/i.test(name))) {
        const put = (entries, depth) => {
          for (const e of entries) {
            const n = safeName(path.basename(e.name));
            if (!n || e.name.startsWith('__MACOSX/')) continue;
            if (/\.zip$/i.test(n) && depth < 3) {
              put(unzip(e.data), depth + 1); // a Gerber zip inside the export zip
              continue;
            }
            fs.writeFileSync(path.join(dir, n), e.data);
            saved.push(n);
          }
        };
        put(unzip(body), 0);
      } else {
        const n = safeName(name);
        fs.writeFileSync(path.join(dir, n), body);
        saved.push(n);
      }
      return send(res, 200, { saved });
    }
    case 'DELETE /api/design/file': {
      fs.rmSync(path.join(designDir(q.p, q.d), safeName(q.name)), { force: true });
      return send(res, 200, { ok: true });
    }
    case 'GET /api/design': {
      const pr = loadProject(q.p);
      return send(res, 200, getDesign(q.p, pr, q.d, loadSettings()));
    }
    case 'POST /api/generate': {
      const g = generate(q.p);
      if (g.text) fs.writeFileSync(path.join(projectDir(q.p), `${safeName(g.name) || 'job'}.pap`), g.text);
      return send(res, 200, g);
    }
    case 'POST /api/upload': {
      const g = generate(q.p);
      if (!g.text) throw httpError(400, g.warnings.join(' '));
      const file = `/jobs/${(safeName(q.name || g.name) || 'job').replace(/\s+/g, '_')}.pap`;
      if (!pi.connected) throw httpError(503, `not connected to the Pi${pi.error ? ': ' + pi.error : ''}`);
      // pap-web answers 202 at once and copies the file to pap-core in the background: wait for its "upload" event
      let onEv;
      const finished = new Promise((resolve) => {
        const timer = setTimeout(() => resolve({ state: 'error', error: 'upload timed out' }), 180000);
        onEv = (e) => {
          if (e.type === 'upload' && e.f.path === file && (e.f.state === 'done' || e.f.state === 'error')) {
            clearTimeout(timer);
            resolve(e.f);
          }
        };
        pi.on('event', onEv);
      });
      try {
        const up = await pi.http('POST', `/api/upload?path=${encodeURIComponent(file)}`, g.text, { 'Content-Type': 'text/plain; charset=utf-8' });
        let upr = {};
        try {
          upr = JSON.parse(up.body.toString('utf8'));
        } catch {
          /* not JSON */
        }
        if (up.status < 200 || up.status >= 300 || upr.ok === false) throw httpError(502, `upload failed: ${upr.error || up.status}`);
        const fin = await finished;
        if (fin.state !== 'done') throw httpError(502, `upload failed: ${fin.error || 'error'}`);
      } finally {
        pi.off('event', onEv);
      }
      const check = await pi.cmd(`CHECK ${file}`, 30000);
      return send(res, 200, { path: file, warnings: g.warnings, stats: g.stats, check });
    }
    // ---- Pi
    case 'GET /api/pi/state':
      return send(res, 200, pi.state());
    case 'POST /api/pi/cmd': {
      const { line, timeout } = await readJsonBody(req);
      const l = String(line || '').replace(/[\r\n]/g, ' ').trim();
      if (!l) throw httpError(400, 'empty command');
      return send(res, 200, await pi.cmd(l, Math.min(+timeout || 30000, 180000)));
    }
    case 'GET /api/pi/events': {
      res.writeHead(200, { 'Content-Type': 'text/event-stream', 'Cache-Control': 'no-store', Connection: 'keep-alive' });
      res.write(`event: state\ndata: ${JSON.stringify(pi.state())}\n\n`);
      sse.add(res);
      const ping = setInterval(() => res.write(': ping\n\n'), 20000);
      req.on('close', () => {
        clearInterval(ping);
        sse.delete(res);
      });
      return;
    }
    case 'GET /api/pi/cam': {
      const cam = q.cam === 'bottom' ? 'bottom' : 'top';
      const r2 = await pi.http('GET', `/api/cam?cam=${cam}`);
      if (r2.status !== 200) return send(res, 503, { ok: false, error: r2.body.toString('utf8').slice(0, 200) });
      res.writeHead(200, { 'Content-Type': 'image/jpeg', 'Cache-Control': 'no-store' });
      return res.end(r2.body);
    }
  }
  if (req.method === 'GET' && !url.pathname.startsWith('/api/')) {
    let rel = decodeURIComponent(url.pathname);
    if (rel.endsWith('/')) rel += 'index.html';
    const file = path.resolve(PUBLIC, '.' + rel);
    if (!file.startsWith(PUBLIC + path.sep)) return send(res, 403, 'forbidden', 'text/plain');
    return fs.readFile(file, (err, data) => {
      if (err) return send(res, 404, 'not found', 'text/plain');
      res.writeHead(200, { 'Content-Type': TYPES[path.extname(file)] || 'application/octet-stream', 'Cache-Control': 'no-cache' });
      res.end(data);
    });
  }
  throw httpError(404, 'unknown call');
}

const server = http.createServer((req, res) => {
  const url = new URL(req.url || '/', 'http://localhost');
  route(req, res, url).catch((e) => {
    if (!res.headersSent) send(res, e.code >= 400 && e.code < 600 ? e.code : 500, { ok: false, error: e.message });
    else res.end();
  });
});

if (require.main === module) {
  pi.configure(loadSettings().pi);
  server.listen(PORT, '127.0.0.1', () => console.log(`[planner] http://localhost:${PORT}  data ${DATA}`));
  server.on('error', (e) => {
    console.error('[planner]', e.message);
    process.exit(1);
  });
}

module.exports = { server, loadSettings };
