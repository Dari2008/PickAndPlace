'use strict';
// Link to pap-web on the Pi: login (cookie), one WebSocket for protocol commands and events,
// camera frames and job upload over HTTP.
//   const pi = new PiLink(); pi.configure({ host, port, password }); await pi.cmd('JOB')
//   pi.on('event', {type, f}) / pi.on('state', {connected, error})
const http = require('node:http');
const crypto = require('node:crypto');
const { EventEmitter } = require('node:events');

class PiLink extends EventEmitter {
  constructor() {
    super();
    this.cfg = { host: '', port: 80, password: '' };
    this.cookie = '';
    this.sock = null;
    this.connected = false;
    this.error = '';
    this.nextId = 1;
    this.waiting = new Map();
    this.retry = null;
    this.buf = Buffer.alloc(0);
    this.frag = [];
  }

  configure(cfg) {
    const changed = cfg.host !== this.cfg.host || +cfg.port !== +this.cfg.port || cfg.password !== this.cfg.password;
    this.cfg = { host: cfg.host || '', port: +cfg.port || 80, password: cfg.password || '' };
    if (changed) {
      this.cookie = '';
      this.close();
      if (this.cfg.host) this.connect();
    }
  }

  state() {
    return { connected: this.connected, error: this.error, host: this.cfg.host, port: this.cfg.port };
  }

  setState(connected, error) {
    this.connected = connected;
    this.error = error || '';
    this.emit('state', this.state());
  }

  request(method, path, body, headers = {}, timeout = 15000) {
    return new Promise((resolve, reject) => {
      const req = http.request(
        { host: this.cfg.host, port: this.cfg.port, method, path, headers: { ...headers, ...(this.cookie ? { Cookie: this.cookie } : {}) }, timeout },
        (res) => {
          const parts = [];
          res.on('data', (d) => parts.push(d));
          res.on('end', () => resolve({ status: res.statusCode, headers: res.headers, body: Buffer.concat(parts) }));
        },
      );
      req.on('timeout', () => req.destroy(new Error('timeout')));
      req.on('error', reject);
      if (body != null) req.write(body);
      req.end();
    });
  }

  async login() {
    const body = `password=${encodeURIComponent(this.cfg.password)}`;
    const r = await this.request('POST', '/api/login', body, { 'Content-Type': 'application/x-www-form-urlencoded', 'Content-Length': Buffer.byteLength(body) });
    if (r.status !== 200) throw new Error(r.status === 401 ? 'wrong password' : `login failed (${r.status})`);
    const sc = [].concat(r.headers['set-cookie'] || []).find((c) => c.startsWith('pap='));
    if (!sc) throw new Error('login: no cookie');
    this.cookie = sc.split(';')[0];
  }

  // HTTP call with a login first when needed (and once more on 401)
  async http(method, path, body, headers) {
    if (!this.cfg.host) throw new Error('no Pi address set (Settings)');
    if (!this.cookie) await this.login();
    let r = await this.request(method, path, body, headers);
    if (r.status === 401) {
      await this.login();
      r = await this.request(method, path, body, headers);
    }
    return r;
  }

  close() {
    clearTimeout(this.retry);
    this.retry = null;
    if (this.sock) {
      this.sock.removeAllListeners();
      this.sock.destroy();
      this.sock = null;
    }
    for (const [, w] of this.waiting) w.resolve({ ok: false, error: 'not connected', records: [] });
    this.waiting.clear();
    if (this.connected) this.setState(false, '');
  }

  scheduleRetry(err) {
    this.setState(false, err);
    clearTimeout(this.retry);
    if (this.cfg.host) this.retry = setTimeout(() => this.connect(), 3000);
  }

  async connect() {
    clearTimeout(this.retry);
    if (!this.cfg.host || this.sock) return;
    try {
      if (!this.cookie) await this.login();
    } catch (e) {
      return this.scheduleRetry(e.message);
    }
    const key = crypto.randomBytes(16).toString('base64');
    const req = http.request({
      host: this.cfg.host,
      port: this.cfg.port,
      path: '/ws',
      headers: { Connection: 'Upgrade', Upgrade: 'websocket', 'Sec-WebSocket-Version': '13', 'Sec-WebSocket-Key': key, Cookie: this.cookie },
      timeout: 8000,
    });
    req.on('timeout', () => req.destroy(new Error('timeout')));
    req.on('response', (res) => {
      if (res.statusCode === 401) this.cookie = '';
      res.resume();
      this.scheduleRetry(`websocket refused (${res.statusCode})`);
    });
    req.on('upgrade', (res, sock) => {
      this.sock = sock;
      this.buf = Buffer.alloc(0);
      sock.setNoDelay(true);
      sock.on('data', (d) => this.onData(d));
      sock.on('close', () => {
        this.sock = null;
        for (const [, w] of this.waiting) w.resolve({ ok: false, error: 'connection lost', records: [] });
        this.waiting.clear();
        this.scheduleRetry('connection lost');
      });
      sock.on('error', () => {});
      this.setState(true, '');
    });
    req.on('error', (e) => this.scheduleRetry(e.message));
    req.end();
  }

  sendFrame(opcode, payload) {
    if (!this.sock) return false;
    const mask = crypto.randomBytes(4);
    const n = payload.length;
    let head;
    if (n < 126) head = Buffer.from([0x80 | opcode, 0x80 | n]);
    else if (n < 65536) {
      head = Buffer.alloc(4);
      head[0] = 0x80 | opcode;
      head[1] = 0x80 | 126;
      head.writeUInt16BE(n, 2);
    } else {
      head = Buffer.alloc(10);
      head[0] = 0x80 | opcode;
      head[1] = 0x80 | 127;
      head.writeBigUInt64BE(BigInt(n), 2);
    }
    const body = Buffer.alloc(n);
    for (let i = 0; i < n; i++) body[i] = payload[i] ^ mask[i & 3];
    this.sock.write(Buffer.concat([head, mask, body]));
    return true;
  }

  onData(d) {
    this.buf = Buffer.concat([this.buf, d]);
    for (;;) {
      if (this.buf.length < 2) return;
      const b0 = this.buf[0], b1 = this.buf[1];
      let len = b1 & 0x7f, off = 2;
      if (len === 126) {
        if (this.buf.length < 4) return;
        len = this.buf.readUInt16BE(2);
        off = 4;
      } else if (len === 127) {
        if (this.buf.length < 10) return;
        len = Number(this.buf.readBigUInt64BE(2));
        off = 10;
      }
      const masked = (b1 & 0x80) !== 0;
      if (masked) off += 4;
      if (this.buf.length < off + len) return;
      let payload = this.buf.subarray(off, off + len);
      if (masked) {
        const m = this.buf.subarray(off - 4, off);
        payload = Buffer.from(payload.map((v, i) => v ^ m[i & 3]));
      }
      this.buf = this.buf.subarray(off + len);
      const op = b0 & 0x0f, fin = (b0 & 0x80) !== 0;
      if (op === 8) {
        this.sock && this.sock.end();
        return;
      }
      if (op === 9) {
        this.sendFrame(10, payload);
        continue;
      }
      if (op === 10) continue;
      if (op === 1 || op === 0) {
        this.frag.push(Buffer.from(payload));
        if (fin) {
          const text = Buffer.concat(this.frag).toString('utf8');
          this.frag = [];
          this.onMessage(text);
        }
      }
    }
  }

  onMessage(text) {
    let m;
    try {
      m = JSON.parse(text);
    } catch {
      return;
    }
    if (m.t === 'reply') {
      const w = this.waiting.get(m.id);
      if (w) {
        clearTimeout(w.timer);
        this.waiting.delete(m.id);
        w.resolve({ ok: !!m.ok, error: m.error || '', records: m.records || [] });
      }
    } else if (m.t === 'ev') this.emit('event', { type: m.type, f: m.f || {} });
    else if (m.t === 'link') this.emit('event', { type: 'link', f: { connected: m.connected ? '1' : '0' } });
    else if (m.t === 'upload') this.emit('event', { type: 'upload', f: m });
  }

  // One protocol command -> { ok, error, records }
  cmd(line, timeout = 30000) {
    return new Promise((resolve) => {
      if (!this.sock) return resolve({ ok: false, error: this.error || 'not connected to the Pi', records: [] });
      const id = this.nextId++;
      const timer = setTimeout(() => {
        this.waiting.delete(id);
        resolve({ ok: false, error: 'no answer (timeout)', records: [] });
      }, timeout);
      this.waiting.set(id, { resolve, timer });
      this.sendFrame(1, Buffer.from(JSON.stringify({ t: 'cmd', id, line: String(line) }), 'utf8'));
    });
  }
}

module.exports = { PiLink };
