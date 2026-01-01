// A local stand-in for the release hosting (Web/DELIVERY.md 7): the page on a plain static host (GitHub Pages: no COOP/COEP, which the
// page's worker adds after one reload) and the data on another origin that behaves like raw.githubusercontent.com (CORS for any
// origin, Cross-Origin-Resource-Policy: cross-origin, every file text/plain with nosniff, max-age=300, single byte ranges, a
// CORS preflight refused with 403), both behind ONE shaped link (a visitor's connection: a token bucket shared by every response,
// plus a round trip per request) and with optional faults on either host (a 429 or 503 for a while, as a rate limit would).
//
//   node host_sim.mjs --page <page folder> --data <data folder> [--data-prefix /<sha>/<folder>/] [--mbit 50] [--rtt 40]
//        [--page-prefix /<folder>/] [--page-port 0] [--data-port 0] [--log <serve.jsonl>] [--fault data:429:60:20] [--fault data:503:100:15 ...]
//
// --fault <host>:<status>:<from s>:<for s>: from <from> seconds after the first request, for <for> seconds, that host answers
// <status> (429 and 503 with Retry-After: 5). Prints one line of JSON when it listens: {"page": <port>, "data": <port>}.
// The log has the lines of serve.py --log-json (t0, t1, path, range, bytes, enc, method), the data host's path without its
// prefix, so Tools/s0_cold_report.py and web_publish.py report read it as they read serve.py's.
// HTTP/1.1 only: a real host speaks HTTP/2 (one connection per origin); the worker's connection budget is not the risk there
// (S0's review: an HTTP/2 stand-in gave the same marks), the missing headers and the second origin are.
import http from 'node:http';
import fs from 'node:fs';
import path from 'node:path';

const args = process.argv.slice(2);
function opt(name, fallback) {
  const i = args.indexOf(name);
  return i >= 0 ? args[i + 1] : fallback;
}
function opts(name) {
  const out = [];
  args.forEach((a, i) => { if (a === name) out.push(args[i + 1]); });
  return out;
}
const pageRoot = path.resolve(opt('--page', '.'));
const dataRoot = path.resolve(opt('--data', '.'));
const slashed = (p) => { if (!p.startsWith('/')) p = '/' + p; return p.endsWith('/') ? p : p + '/'; };
const prefix = slashed(opt('--data-prefix', '/'));
// the path the page is served under (a demo folder of a site: the worker's scope and every relative URL then live below it)
const pagePrefix = slashed(opt('--page-prefix', '/'));
const mbit = Number(opt('--mbit', '50'));
const rtt = Number(opt('--rtt', '40'));
const logPath = opt('--log', '');
const faults = opts('--fault').map((f) => {
  const [host, status, from, dur] = f.split(':');
  return { host, status: Number(status), from: Number(from), dur: Number(dur) };
});
const MIME = { '.html': 'text/html; charset=utf-8', '.js': 'text/javascript', '.mjs': 'text/javascript', '.json': 'application/json',
  '.wasm': 'application/wasm', '.png': 'image/png', '.svg': 'image/svg+xml', '.webmanifest': 'application/manifest+json',
  '.txt': 'text/plain; charset=utf-8', '.css': 'text/css' };

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
// the link: one bucket for both hosts; every chunk takes its share of the time in the order it asks
let linkFree = 0;
async function take(bytes) {
  const now = Date.now();
  const start = Math.max(now, linkFree);
  linkFree = start + (bytes / (mbit * 1e6 / 8)) * 1000;
  const wait = linkFree - now;
  if (mbit > 0 && wait > 0) await sleep(wait);
}
let firstRequest = 0;
// (without --log nothing is kept: the lines used to pile up in memory for the whole run)
function log(rec) {
  if (!logPath) return;
  try { fs.appendFileSync(logPath, JSON.stringify(rec) + '\n'); } catch { /* the log is for the reports */ }
}
async function write(res, buffer) {
  const CHUNK = 64 * 1024;
  for (let at = 0; at < buffer.length; at += CHUNK) {
    const part = buffer.subarray(at, Math.min(buffer.length, at + CHUNK));
    await take(part.length);
    if (res.destroyed) return false;
    if (!res.write(part)) await new Promise((r) => res.once('drain', r).once('close', r));
  }
  return true;
}
function faultFor(host) {
  if (!firstRequest) return null;
  const t = (Date.now() - firstRequest) / 1000;
  return faults.find((f) => f.host === host && t >= f.from && t < f.from + f.dur) || null;
}

function handler(host, root, strip) {
  return async (req, res) => {
    if (!firstRequest) firstRequest = Date.now();
    const t0 = Date.now() / 1000;
    const url = new URL(req.url, 'http://x');
    let rel = decodeURIComponent(url.pathname);
    if (strip) {
      if (!rel.startsWith(strip)) rel = null;
      else rel = '/' + rel.slice(strip.length);
    }
    const finish = (status, bytes, range) => log({ t0, t1: Date.now() / 1000, path: rel || url.pathname, range: range || null, bytes, enc: null, method: req.method, host, status });
    // the data host is raw.githubusercontent.com's behaviour: CORS for any origin, no preflight
    const base = host === 'data'
      ? { 'Access-Control-Allow-Origin': '*', 'Cross-Origin-Resource-Policy': 'cross-origin', 'X-Content-Type-Options': 'nosniff', 'Cache-Control': 'max-age=300', 'Content-Security-Policy': "default-src 'none'; style-src 'unsafe-inline'; sandbox" }
      : { 'Access-Control-Allow-Origin': '*', 'Cache-Control': 'max-age=600' };
    await sleep(rtt);
    if (req.method === 'OPTIONS' && host === 'data') { res.writeHead(403, base); res.end(); return finish(403, 0); }
    const fault = faultFor(host);
    if (fault) {
      res.writeHead(fault.status, { ...base, 'Retry-After': '5', 'Content-Length': '0' });
      res.end();
      return finish(fault.status, 0);
    }
    if (rel === null || rel.includes('..')) { res.writeHead(404, base); res.end(); return finish(404, 0); }
    let file = path.join(root, rel);
    if (host === 'page' && (rel === '/' || (rel || '').endsWith('/'))) file = path.join(file, 'index.html');
    let stat;
    try { stat = fs.statSync(file); } catch { stat = null; }
    if (!stat || !stat.isFile()) { res.writeHead(404, base); res.end('not found'); return finish(404, 0); }
    const type = host === 'data' ? 'text/plain; charset=utf-8' : (MIME[path.extname(file).toLowerCase()] || 'application/octet-stream');
    let start = 0, end = stat.size - 1, status = 200;
    const range = req.headers.range;
    if (range) {
      const m = /^bytes=(\d*)-(\d*)$/.exec(range.trim());
      if (m && (m[1] !== '' || m[2] !== '')) {
        if (m[1] === '') { start = Math.max(0, stat.size - Number(m[2])); }
        else { start = Number(m[1]); if (m[2] !== '') end = Math.min(Number(m[2]), stat.size - 1); }
        if (start >= stat.size || start > end) { res.writeHead(416, { ...base, 'Content-Range': `bytes */${stat.size}` }); res.end(); return finish(416, 0, range); }
        status = 206;
      }
    }
    const length = end - start + 1;
    const headers = { ...base, 'Content-Type': type, 'Content-Length': String(length), 'Accept-Ranges': 'bytes' };
    if (status === 206) headers['Content-Range'] = `bytes ${start}-${end}/${stat.size}`;
    res.writeHead(status, headers);
    if (req.method === 'HEAD') { res.end(); return finish(status, 0, range); }
    let sent = 0;
    const fd = await fs.promises.open(file, 'r');
    try {
      for (let at = start; at <= end; at += 1 << 20) {
        const n = Math.min(1 << 20, end - at + 1);
        const buf = Buffer.allocUnsafe(n);
        await fd.read(buf, 0, n, at);
        if (!(await write(res, buf))) break;
        sent += n;
      }
    } finally { await fd.close(); }
    res.end();
    finish(status, sent, range);
  };
}

function listen(server, port) {
  return new Promise((resolve) => server.listen(port, '127.0.0.1', () => resolve(server.address().port)));
}
const pageServer = http.createServer(handler('page', pageRoot, pagePrefix === '/' ? null : pagePrefix));
const dataServer = http.createServer(handler('data', dataRoot, prefix));
for (const s of [pageServer, dataServer]) { s.keepAliveTimeout = 65000; s.headersTimeout = 70000; }
const pagePort = await listen(pageServer, Number(opt('--page-port', '0')));
const dataPort = await listen(dataServer, Number(opt('--data-port', '0')));
console.log(JSON.stringify({ page: pagePort, data: dataPort, prefix }));
process.on('SIGTERM', () => process.exit(0));
