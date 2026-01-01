// Unit test of sw_ondemand.js in Node (18+; no packages): the worker runs against a mock service worker global, Cache Storage
// and data host. It checks the range -> block -> part mapping (aligned parts, parts cut inside a block, packs, compressed blocks),
// that nothing is fetched before it is read (the stock page's prefetch messages start nothing), caching, and the answers' edges.
//
//   node Web/test_sw_ondemand.mjs                                   the synthetic tests
//   node Web/test_sw_ondemand.mjs --published <folder> [--stage <staged folder>] [--reads 40]
//       also reads every game file of a web_publish.py build through the worker, whole and at random ranges, against its
//       listed sha1 and (with --stage) the stage's own bytes
import { readFileSync, openSync, readSync, closeSync, statSync } from 'node:fs';
import { createHash } from 'node:crypto';
import { deflateRawSync, zstdCompressSync, crc32 as zcrc32 } from 'node:zlib';
import { fileURLToPath } from 'node:url';
import path from 'node:path';

const HERE = path.dirname(fileURLToPath(import.meta.url));
const CODE = readFileSync(path.join(HERE, 'sw_ondemand.js'), 'utf8');
let failures = 0, passes = 0;
function check(ok, what) {
  if (ok) { passes++; return; }
  failures++;
  console.log('FAIL ' + what);
}
const sha1 = (bytes) => createHash('sha1').update(bytes).digest('hex');
const same = (a, b) => a.length === b.length && Buffer.compare(Buffer.from(a.buffer, a.byteOffset, a.length), Buffer.from(b.buffer, b.byteOffset, b.length)) === 0;

// --- fixtures ---------------------------------------------------------------------------------------------------------------
// deterministic bytes: 'noise' does not compress, 'text' does
function bytesOf(kind, size, seed) {
  const out = new Uint8Array(size);
  let x = seed >>> 0 || 1;
  for (let i = 0; i < size; i++) {
    x ^= x << 13; x >>>= 0; x ^= x >>> 17; x ^= x << 5; x >>>= 0;
    out[i] = kind === 'noise' ? x & 255 : 'abcdefgh ijk\n'.charCodeAt((x >>> 8) % 13) ^ (i % 997 === 0 ? 1 : 0);
  }
  return out;
}
const crcOf = (b) => (zcrc32 ? zcrc32(b) : 0) >>> 0;
// the byte planes of a block (web_publish.py's sh: all first bytes of n-byte units, then all second bytes, ..., then the rest)
function planes(b, n) {
  const units = Math.floor(b.length / n), o = new Uint8Array(b.length);
  for (let k = 0; k < n; k++) for (let i = 0; i < units; i++) o[k * units + i] = b[i * n + k];
  o.set(b.subarray(units * n), units * n);
  return o;
}
// One file as stored blocks: {entry (without segs), stored}. z: true (raw deflate) or 'zstd' (one frame a block), sh: byte planes (zstd)
function blocks(bytes, bs, z, sh = 0) {
  const n = Math.ceil(bytes.length / bs);
  let crc = '';
  const parts = [], c = [];
  for (let i = 0; i < n; i++) {
    const b = bytes.subarray(i * bs, Math.min(bytes.length, (i + 1) * bs));
    crc += crcOf(b).toString(16).padStart(8, '0');
    let s = b;
    if (z === 'zstd') { const d = zstdCompressSync(sh > 1 ? planes(b, sh) : b); if (d.length < b.length) s = new Uint8Array(d); }
    else if (z) { const d = deflateRawSync(b); if (d.length < b.length) s = new Uint8Array(d); }
    parts.push(s);
    c.push(s.length);
  }
  const stored = new Uint8Array(c.reduce((a, b) => a + b, 0));
  let at = 0;
  for (const p of parts) { stored.set(p, at); at += p.length; }
  const entry = { size: bytes.length, sha1: sha1(bytes), bs, crc };
  if (z) { entry.z = z === 'zstd' ? 'zstd' : 'deflate-raw'; entry.c = c; if (z === 'zstd' && sh) entry.sh = sh; }
  return { entry, stored };
}
// A layout builder: data files and file entries, as web_publish.py writes them (and more: cuts inside blocks)
class Layout {
  constructor(base = '') { this.base = base; this.data = []; this.files = {}; this.host = new Map(); this.originals = new Map(); }
  addData(url, bytes) { this.data.push({ url, size: bytes.length, sha1: sha1(bytes) }); this.host.set(url, bytes); return this.data.length - 1; }
  // cuts: stored offsets where a new data file starts (any offsets: block boundaries or not)
  add(url, bytes, { bs = 4096, z = false, sh = 0, cuts = [] } = {}) {
    const { entry, stored } = blocks(bytes, bs, z, sh);
    const edges = [0, ...cuts.filter((x) => x > 0 && x < stored.length), stored.length];
    entry.segs = [];
    for (let k = 0; k + 1 < edges.length; k++) {
      const name = edges.length > 2 ? `${url}${z ? '.odz' : ''}.p${String(k).padStart(3, '0')}` : url + (z ? '.odz' : '');
      const index = this.addData(name, stored.slice(edges[k], edges[k + 1]));
      entry.segs.push([index, 0, edges[k + 1] - edges[k]]);
    }
    this.files[url] = entry;
    this.originals.set(url, bytes);
    return entry;
  }
  // small files one after another in one data file
  pack(name, items, { bs = 4096, z = false, gap = 7 } = {}) {
    const chunks = [];
    let at = gap;   // (an offset that is no block boundary)
    const placed = [];
    chunks.push(new Uint8Array(gap));
    for (const [url, bytes] of items) {
      const { entry, stored } = blocks(bytes, bs, z);
      placed.push([url, entry, at, stored.length]);
      chunks.push(stored);
      at += stored.length;
    }
    const all = new Uint8Array(at);
    let o = 0;
    for (const c of chunks) { all.set(c, o); o += c.length; }
    const index = this.addData(name, all);
    for (const [url, entry, off, len] of placed) { entry.segs = [[index, off, len]]; this.files[url] = entry; }
    for (const [url, bytes] of items) this.originals.set(url, bytes);
  }
  manifest() { return { format: 'ue-ondemand/1', id: 'test', base: this.base, block: 4096, data: this.data, files: this.files }; }
}

// --- the mock service worker world ----------------------------------------------------------------------------------------
function mockCaches(shared) {
  const stores = shared || new Map();
  const keyOf = (k) => (typeof k === 'string' ? k : k.url);
  return {
    stores,
    async open(name) {
      if (!stores.has(name)) stores.set(name, new Map());
      const m = stores.get(name);
      return {
        async match(k) { const v = m.get(keyOf(k)); return v ? new Response(v.slice()) : undefined; },
        async put(k, response) { m.set(keyOf(k), new Uint8Array(await response.arrayBuffer())); },
        async delete(k) { return m.delete(keyOf(k)); },
        async keys() { return [...m.keys()].map((url) => ({ url })); },
      };
    },
    async delete(name) { return stores.delete(name); },
    async has(name) { return stores.has(name); },
    async keys() { return [...stores.keys()]; },
  };
}
// The host: files by absolute URL; Range answered 206 (or ignored on request, or corrupted); every request logged
function mockHost(origin, files, opts = {}) {
  const log = [];
  const get = (url) => (opts.read ? opts.read(url) : files.get(url));
  async function fetchFn(input, init = {}) {
    const url = typeof input === 'string' ? input : input.url;
    const plain = url.split('?')[0];
    const h = init.headers || (typeof input === 'object' && input.headers) || {};
    const range = typeof h.get === 'function' ? h.get('Range') : h.Range || h.range || null;
    log.push({ url: plain, range, init });
    if (opts.fail && opts.fail(plain, range, log)) throw new TypeError('Failed to fetch');
    let bytes = get(plain);
    if (!bytes) return new Response('missing', { status: 404 });
    if (typeof bytes === 'string') return new Response(bytes, { status: 200, headers: { 'Content-Type': 'application/json' } });
    if (opts.corrupt) bytes = opts.corrupt(plain, bytes) || bytes;
    if (range && !opts.noRanges) {
      const m = /^bytes=(\d+)-(\d*)$/.exec(range);
      const a = Number(m[1]), b = m[2] === '' ? bytes.length - 1 : Math.min(Number(m[2]), bytes.length - 1);
      if (a >= bytes.length) return new Response(null, { status: 416, headers: { 'Content-Range': `bytes */${bytes.length}` } });
      return new Response(bytes.slice(a, b + 1), { status: 206, headers: { 'Content-Range': `bytes ${a}-${b}/${bytes.length}` } });
    }
    return new Response(bytes.slice(), { status: 200 });
  }
  return { fetch: fetchFn, log, origin, files };
}
const SCOPE = 'https://game.test/app/';
// the worker's failure timings, shortened for the test (sw_ondemand.js TUNE): the same rules on a millisecond scale
const FAST = { RETRY_BASE_MS: 5, RETRY_MAX_MS: 40, RETRY_AFTER_MAX_MS: 300, READ_BUDGET_MS: 250, PREFETCH_BUDGET_MS: 500,
  STALL_RUN_MS: 120, STALL_QUIET_MS: 60, STALL_HARD_MS: 600 };
// keep: the visitor chose to keep the data, so the data cache exists (sw_ondemand.js, "Storage"); false: memory only, no cache exists
const CACHE_NAME = 'ue-od-v1:' + new URL(SCOPE).pathname;
function startWorker({ layout, host, sharedCaches, swQuery = '', manifestText, tune = FAST, keep = true } = {}) {
  const listeners = {};
  const posted = [];
  let exposed = null;
  const self = {
    registration: { scope: SCOPE, unregister: async () => true },
    location: { href: SCOPE + 'sw.js' + swQuery },
    clients: {
      matchAll: async () => [{ id: 'page1', type: 'window', url: SCOPE + 'index.html', postMessage: (m) => posted.push(m) }],
      claim: async () => {}, get: async () => null,
    },
    skipWaiting: () => {},
    addEventListener: (type, fn) => { (listeners[type] = listeners[type] || []).push(fn); },
    __odExpose: (x) => { exposed = x; },
    __odTune: tune,
  };
  if (layout && !host) {
    const files = new Map();
    files.set(SCOPE + 'ondemand.json', manifestText || JSON.stringify(layout.manifest()));
    const base = new URL(layout.base || '', SCOPE).href;
    for (const [url, bytes] of layout.host) files.set(new URL(url, base).href, bytes);
    host = mockHost(SCOPE, files);
  }
  const caches = mockCaches(sharedCaches);
  if (keep && !caches.stores.has(CACHE_NAME)) caches.stores.set(CACHE_NAME, new Map());
  new Function('self', 'caches', 'fetch', CODE)(self, caches, (i, init) => host.fetch(i, init));
  const w = { self, listeners, posted, caches, host, get exposed() { return exposed; } };
  w.request = async (url, { range, method = 'GET', clientId = 'page1', mode = 'cors', destination = '' } = {}) => {
    const headers = new Headers();
    if (range) headers.set('Range', range);
    let responded = null;
    const waits = [];
    const event = { request: { url: new URL(url, SCOPE).href, method, headers, mode, destination }, clientId,
      respondWith: (p) => { responded = Promise.resolve(p); }, waitUntil: (p) => { waits.push(p); } };
    for (const fn of listeners.fetch) fn(event);
    if (!responded) { await Promise.all(waits); return { passthrough: true }; }
    let res;
    try { res = await responded; } catch (e) { await Promise.allSettled(waits); return { error: e }; }
    let bytes = null;
    try { bytes = new Uint8Array(await res.arrayBuffer()); } catch (e) { await Promise.allSettled(waits); return { res, error: e }; }
    await Promise.allSettled(waits);
    return { res, bytes };
  };
  w.message = async (data) => {
    const waits = [];
    for (const fn of listeners.message || []) fn({ data, source: { id: 'page1', type: 'window', postMessage: (m) => posted.push(m) }, waitUntil: (p) => waits.push(p) });
    await Promise.allSettled(waits);
  };
  w.dataRequests = () => host.log.filter((r) => !r.url.endsWith('/ondemand.json'));
  return w;
}
const slice = (bytes, a, b) => bytes.subarray(a, b + 1);
const NAME = (u) => u.split('/').pop();

// --- the tests -------------------------------------------------------------------------------------------------------------
async function synthetic() {
  const L = new Layout();
  const BS = 4096;
  const raw = L.add('Game/Content/Paks/raw.ucas', bytesOf('noise', 10 * BS + 123, 1));
  const parted = L.add('Game/Content/Paks/big.ucas', bytesOf('noise', 9 * BS + 77, 2), { cuts: [3 * BS, 6 * BS] });
  // parts cut inside blocks: block 2 lies in data files 0 and 1, block 5 in 1 and 2
  L.add('Engine/odd.bin', bytesOf('noise', 7 * BS, 3), { cuts: [2 * BS + 1000, 5 * BS + 5] });
  // compressed, in parts (cut at stored offsets inside blocks too)
  const textBytes = bytesOf('text', 12 * BS + 999, 4);
  const tb = blocks(textBytes, BS, true).stored.length;
  L.add('Game/Binaries/Wasm/Game.wasm', textBytes, { z: true, cuts: [Math.floor(tb / 3), Math.floor(tb / 3) * 2 + 3] });
  L.add('Engine/model.dna', bytesOf('text', 5 * BS + 1, 5), { z: true });
  L.pack('ondemand-packs/pack-000.bin', [
    ['Engine/a.json', bytesOf('text', 1500, 6)], ['Engine/b.json', bytesOf('noise', BS + 10, 7)], ['Engine/c.json', bytesOf('text', 3 * BS, 8)]]);
  L.pack('ondemand-packs/pack-001.bin', [['Engine/d.bin', bytesOf('text', 2 * BS + 5, 9)]], { z: true });
  L.add('Engine/empty.ini', new Uint8Array(0));
  // zstd: text without byte planes in parts (cut inside stored blocks), floats with four planes (and a last block with a rest that
  // fills no unit), noise whose blocks do not shrink (stored raw inside a zstd file)
  const floats = new Uint8Array(6 * BS + 13);
  {
    const f = new Float32Array(floats.buffer, 0, Math.floor(floats.length / 4));
    for (let i = 0; i < f.length; i++) f[i] = Math.sin(i * 0.001) * 3 + (i % 17) * 1e-3;
    floats.set(bytesOf('noise', 1, 77), floats.length - 1);
  }
  const zt = blocks(bytesOf('text', 9 * BS + 31, 21), BS, 'zstd').stored.length;
  L.add('Engine/ztext.dna', bytesOf('text', 9 * BS + 31, 21), { z: 'zstd', cuts: [Math.floor(zt / 2) + 7] });
  L.add('Engine/zfloats.pca', floats, { z: 'zstd', sh: 4 });
  L.add('Engine/znoise.bin', bytesOf('noise', 3 * BS + 5, 22), { z: 'zstd' });
  const orig = (u) => L.originals.get(u);

  // 1. nothing before a read: the stock page's messages start nothing
  {
    const w = startWorker({ layout: L });
    await w.message({ type: 'bind', files: Object.entries(L.files).map(([url, f]) => ({ url, size: f.size, sha1: f.sha1 })) });
    for (const type of ['prefetch', 'prefetch-file', 'prefetch-late']) await w.message({ type, url: 'Engine/a.json' });
    await w.message({ type: 'prefetch-tier', tier: 'deferred' });
    await new Promise((r) => setTimeout(r, 50));
    check(w.host.log.length === 1 && w.host.log[0].url === SCOPE + 'ondemand.json', `no prefetch: only the list is fetched (${w.host.log.map((r) => NAME(r.url)).join(', ')})`);
    check(w.posted.some((m) => m.type === 'log' && /NO_PREFETCH 'prefetch'/.test(m.text)), 'no prefetch: the worker says it ignored prefetch');
    const head = await w.request('Game/Content/Paks/big.ucas', { method: 'HEAD' });
    check(head.res.status === 200 && head.res.headers.get('Content-Length') === String(parted.size) && w.dataRequests().length === 0, 'HEAD: the size from the list, no data request');
  }
  // 2. a range read fetches its blocks only, once
  {
    const w = startWorker({ layout: L });
    const a = 2 * BS + 100, b = 4 * BS + 10;
    const r = await w.request('Game/Content/Paks/raw.ucas', { range: `bytes=${a}-${b}` });
    check(r.res.status === 206 && r.res.headers.get('Content-Range') === `bytes ${a}-${b}/${raw.size}` && same(r.bytes, slice(orig('Game/Content/Paks/raw.ucas'), a, b)), 'range read: 206, Content-Range and the bytes');
    const reqs = w.dataRequests();
    check(reqs.length === 1 && reqs[0].range === `bytes=${2 * BS}-${5 * BS - 1}`, `range read: one request for blocks 2-4 only (${reqs.map((x) => x.range)})`);
    check(reqs[0].init.cache === 'no-store' && reqs[0].init.credentials === 'omit', 'range read: no-store, no credentials');
    const again = await w.request('Game/Content/Paks/raw.ucas', { range: `bytes=${a + 5}-${b - 5}` });
    check(same(again.bytes, slice(orig('Game/Content/Paks/raw.ucas'), a + 5, b - 5)) && w.dataRequests().length === 1, 'range read again: from memory, no request');
    // a new worker with the same Cache Storage: from the cache
    const w2 = startWorker({ layout: L, sharedCaches: w.caches.stores });
    const third = await w2.request('Game/Content/Paks/raw.ucas', { range: `bytes=${a}-${b}` });
    check(same(third.bytes, slice(orig('Game/Content/Paks/raw.ucas'), a, b)) && w2.dataRequests().length === 0, 'range read in a new worker: from Cache Storage, no request');
    const next = await w2.request('Game/Content/Paks/raw.ucas', { range: `bytes=${3 * BS}-${6 * BS + 1}` });
    const r2 = w2.dataRequests();
    check(same(next.bytes, slice(orig('Game/Content/Paks/raw.ucas'), 3 * BS, 6 * BS + 1)) && r2.length === 1 && r2[0].range === `bytes=${5 * BS}-${7 * BS - 1}`, `overlapping read: only the blocks not stored (${r2.map((x) => x.range)})`);
  }
  // 2b. storage: memory only until the visitor chose to keep the data; then the data cache; Delete stops the writes
  {
    const rawPath = 'Game/Content/Paks/raw.ucas';
    const a = 2 * BS + 100, b = 4 * BS + 10;
    const m = startWorker({ layout: L, keep: false });
    const r = await m.request(rawPath, { range: `bytes=${a}-${b}` });
    check(r.res.status === 206 && same(r.bytes, slice(orig(rawPath), a, b)), 'memory only: the read is answered');
    const listRequest = m.host.log.find((x) => x.url === SCOPE + 'ondemand.json');
    check(listRequest && listRequest.init.cache === 'no-store' && m.dataRequests().length > 0 && m.dataRequests().every((x) => x.init.cache === 'no-store'),
      'memory only: the list and every data request are no-store (the browser\'s HTTP cache keeps nothing)');
    check(m.caches.stores.size === 0 && m.exposed.stats.cachePuts === 0 && m.exposed.stats.keeping === false, 'memory only: no Cache Storage is made or written');
    const again = await m.request(rawPath, { range: `bytes=${a + 5}-${b - 5}` });
    check(same(again.bytes, slice(orig(rawPath), a + 5, b - 5)) && m.dataRequests().length === 1, 'memory only: a block read again comes from memory');
    check(m.exposed.stats.ramBlocks >= 3 && m.exposed.stats.ramBytes >= 3 * BS, `memory only: the blocks are held in the worker's memory (${m.exposed.stats.ramBlocks} blocks)`);
    // a new worker (a new visit): nothing was kept, the blocks come from the network again
    const m2 = startWorker({ layout: L, keep: false, sharedCaches: m.caches.stores });
    const third = await m2.request(rawPath, { range: `bytes=${a}-${b}` });
    check(same(third.bytes, slice(orig(rawPath), a, b)) && m2.dataRequests().length === 1, 'memory only: a new visit downloads again');
    // the visitor ticks the box: the page makes the data cache and says so; from then on the worker writes to it
    m2.caches.stores.set(CACHE_NAME, new Map());
    await m2.message({ type: 'mwh-keep', on: true, id: 1 });
    check(m2.posted.some((x) => x.type === 'mwh-keep' && x.on === true && x.id === 1) && m2.exposed.stats.keeping === true, 'keep: the worker says it keeps');
    const c = 6 * BS + 1, d = 7 * BS + 5;
    const fourth = await m2.request(rawPath, { range: `bytes=${c}-${d}` });
    check(same(fourth.bytes, slice(orig(rawPath), c, d)) && m2.caches.stores.get(CACHE_NAME).size >= 2 && m2.exposed.stats.cachePuts >= 2, `keep: the blocks are written to the data cache (${m2.caches.stores.get(CACHE_NAME).size} entries)`);
    // Delete: the worker stops writing, then the page deletes the cache
    await m2.message({ type: 'mwh-keep', on: false, id: 2 });
    check(m2.posted.some((x) => x.type === 'mwh-keep' && x.on === false && x.id === 2) && m2.exposed.stats.keeping === false, 'delete: the worker says it stopped writing');
    m2.caches.stores.delete(CACHE_NAME);
    const putsBefore = m2.exposed.stats.cachePuts;
    const fifth = await m2.request(rawPath, { range: `bytes=${8 * BS + 1}-${9 * BS + 5}` });
    check(fifth.res.status === 206 && m2.caches.stores.size === 0 && m2.exposed.stats.cachePuts === putsBefore, 'delete: nothing is written again, no cache is made');
  }
  // 3. parts at block boundaries: a read across a boundary is one request per part
  {
    const w = startWorker({ layout: L });
    const a = 3 * BS - 500, b = 3 * BS + 500;
    const r = await w.request('Game/Content/Paks/big.ucas', { range: `bytes=${a}-${b}` });
    const reqs = w.dataRequests();
    check(same(r.bytes, slice(orig('Game/Content/Paks/big.ucas'), a, b)), 'across parts: the bytes');
    check(reqs.length === 2 && NAME(reqs[0].url) === 'big.ucas.p000' && reqs[0].range === `bytes=${2 * BS}-${3 * BS - 1}`
      && NAME(reqs[1].url) === 'big.ucas.p001' && reqs[1].range === `bytes=0-${BS - 1}`, `across parts: the end of part 0 and the start of part 1 (${reqs.map((x) => NAME(x.url) + ' ' + x.range).join('; ')})`);
    check(w.posted.some((m) => m.type === 'log' && /NET Game\/Content\/Paks\/big\.ucas blocks 2-3 .*big\.ucas\.p000 .* \+ big\.ucas\.p001 0-/.test(m.text)), 'across parts: the NET line names both parts');
    const last = await w.request('Game/Content/Paks/big.ucas', { range: `bytes=${parted.size - 10}-` });
    check(same(last.bytes, slice(orig('Game/Content/Paks/big.ucas'), parted.size - 10, parted.size - 1)) && NAME(w.dataRequests().at(-1).url) === 'big.ucas.p002', 'open-ended range at the end: the last part');
    // a small read (a size probe or a header: its own bytes only) across the boundary maps the same way
    const w2 = startWorker({ layout: L });
    const tiny = await w2.request('Game/Content/Paks/big.ucas', { range: `bytes=${3 * BS - 50}-${3 * BS + 50}` });
    const t = w2.dataRequests();
    check(same(tiny.bytes, slice(orig('Game/Content/Paks/big.ucas'), 3 * BS - 50, 3 * BS + 50)) && t.length === 2
      && t[0].range === `bytes=${3 * BS - 50}-${3 * BS - 1}` && t[1].range === 'bytes=0-50', `small read across parts: its own bytes from both (${t.map((x) => NAME(x.url) + ' ' + x.range).join('; ')})`);
  }
  // 4. parts cut inside a block: the block is joined from two data files
  {
    const w = startWorker({ layout: L });
    const r = await w.request('Engine/odd.bin', { range: `bytes=${2 * BS + 500}-${2 * BS + 1500}` });
    const reqs = w.dataRequests();
    check(same(r.bytes, slice(orig('Engine/odd.bin'), 2 * BS + 500, 2 * BS + 1500)), 'block in two data files: the bytes');
    check(reqs.length === 2 && reqs[0].range === `bytes=${2 * BS}-${2 * BS + 999}` && reqs[1].range === `bytes=0-${BS - 1001}`, `block in two data files: two pieces (${reqs.map((x) => NAME(x.url) + ' ' + x.range).join('; ')})`);
    const all = await w.request('Engine/odd.bin');
    check(all.res.status === 200 && same(all.bytes, orig('Engine/odd.bin')), 'block in two data files: the whole file');
  }
  // 5. compressed blocks in parts: random ranges against the original
  {
    const w = startWorker({ layout: L });
    const bytes = orig('Game/Binaries/Wasm/Game.wasm');
    let ok = true;
    let x = 12345;
    for (let k = 0; k < 150; k++) {
      x = (x * 1103515245 + 12345) >>> 0;
      const a = x % bytes.length;
      x = (x * 1103515245 + 12345) >>> 0;
      const b = Math.min(bytes.length - 1, a + (x % (3 * BS)));
      const r = await w.request('Game/Binaries/Wasm/Game.wasm', { range: `bytes=${a}-${b}` });
      if (!r.res || r.res.status !== 206 || !same(r.bytes, slice(bytes, a, b))) { ok = false; console.log('  range', a, b, r.res && r.res.status); break; }
    }
    check(ok, 'compressed, in parts: 150 random ranges read back right');
    const fresh = startWorker({ layout: L });
    const whole = await fresh.request('Game/Binaries/Wasm/Game.wasm');
    check(whole.res.status === 200 && whole.res.headers.get('Content-Type') === 'application/wasm' && whole.res.headers.get('Content-Length') === String(bytes.length) && same(whole.bytes, bytes), 'compressed, whole: 200, application/wasm and the bytes');
    const stored = L.data.filter((d) => d.url.startsWith('Game/Binaries/Wasm/Game.wasm.odz')).reduce((a, d) => a + d.size, 0);
    check(fresh.dataRequests().every((r) => !r.range || /^bytes=\d+-\d+$/.test(r.range)) && stored < bytes.length, `compressed: ${stored} stored bytes for ${bytes.length}`);
    check(fresh.posted.some((m) => m.type === 'progress' && m.url === SCOPE + 'Game/Binaries/Wasm/Game.wasm' && m.loaded === bytes.length), 'whole read of the module: progress up to its size');
    const small = await fresh.request('Engine/model.dna', { range: 'bytes=10-20' });
    check(same(small.bytes, slice(orig('Engine/model.dna'), 10, 20)), 'compressed, unsplit: a small range');
  }
  // 5b. zstd blocks, with and without byte planes, a raw block inside a zstd file, a frame that does not decode
  {
    const w = startWorker({ layout: L });
    let ok = true, x = 777;
    for (const u of ['Engine/ztext.dna', 'Engine/zfloats.pca', 'Engine/znoise.bin']) {
      const bytes = orig(u);
      for (let k = 0; k < 60 && ok; k++) {
        x = (x * 1103515245 + 12345) >>> 0;
        const a = x % bytes.length;
        x = (x * 1103515245 + 12345) >>> 0;
        const b = Math.min(bytes.length - 1, a + (x % (2 * BS)));
        const r = await w.request(u, { range: `bytes=${a}-${b}` });
        if (!r.res || r.res.status !== 206 || !same(r.bytes, slice(bytes, a, b))) { ok = false; console.log('  zstd range', u, a, b, r.res && r.res.status); }
      }
      const fresh = startWorker({ layout: L });
      const whole = await fresh.request(u);
      check(whole.res.status === 200 && same(whole.bytes, bytes), `zstd: ${u} read whole, the bytes`);
    }
    check(ok, 'zstd: 180 random ranges of three files read back right');
    const stored = (u) => L.files[u].c.reduce((a, b) => a + b, 0);
    check(stored('Engine/ztext.dna') < orig('Engine/ztext.dna').length * 0.6 && stored('Engine/zfloats.pca') < orig('Engine/zfloats.pca').length * 0.9
      && stored('Engine/znoise.bin') === orig('Engine/znoise.bin').length, `zstd: text ${stored('Engine/ztext.dna')} of ${orig('Engine/ztext.dna').length}, floats ${stored('Engine/zfloats.pca')} of ${orig('Engine/zfloats.pca').length}, noise stored raw`);
    // the same floats without byte planes compress worse: the planes are what the entry says they are
    const plain = blocks(orig('Engine/zfloats.pca'), BS, 'zstd', 0).stored.length;
    check(L.files['Engine/zfloats.pca'].sh === 4 && stored('Engine/zfloats.pca') < plain, `zstd: byte planes keep ${stored('Engine/zfloats.pca')} bytes against ${plain} without`);
    // a frame that does not decode is a bad block: tried once more, then a 502, nothing stored
    const files = new Map([[SCOPE + 'ondemand.json', JSON.stringify(L.manifest())]]);
    for (const [u, b] of L.host) files.set(SCOPE + u, b);
    const dataUrl = SCOPE + L.data[L.files['Engine/ztext.dna'].segs[0][0]].url;
    const bad = mockHost(SCOPE, files, { corrupt: (u, b) => (u === dataUrl ? Object.assign(b.slice(), { [2]: b[2] ^ 255, [3]: b[3] ^ 255 }) : null) });
    const wb = startWorker({ layout: L, host: bad });
    const r = await wb.request('Engine/ztext.dna', { range: `bytes=0-10` });
    check(r.res && r.res.status === 502 && wb.posted.some((m) => m.type === 'log' && /RETRY .*does not decode/.test(m.text)), `zstd: a frame that does not decode is tried once more, then 502 (${r.res && r.res.status})`);
  }
  // 6. packs: each file at its own offset in a shared data file
  {
    const w = startWorker({ layout: L });
    for (const u of ['Engine/a.json', 'Engine/b.json', 'Engine/c.json', 'Engine/d.bin']) {
      const r = await w.request(u, { range: 'bytes=0-2097151' });
      const bytes = orig(u);
      check(r.res.status === 206 && r.res.headers.get('Content-Range') === `bytes 0-${bytes.length - 1}/${bytes.length}` && same(r.bytes, bytes), `pack: ${u} read whole by a clamped range`);
    }
    const reqs = w.dataRequests();
    check(reqs.every((r) => NAME(r.url).startsWith('pack-')) && reqs[0].range === `bytes=7-${7 + 1500 - 1}`, `pack: ranges inside the pack (${reqs.map((r) => NAME(r.url) + ' ' + r.range).join('; ')})`);
  }
  // 7. edges: 416, suffix ranges, empty file, the sliver, slashes, unlisted files
  {
    const w = startWorker({ layout: L });
    const past = await w.request('Game/Content/Paks/raw.ucas', { range: `bytes=${raw.size}-` });
    check(past.res.status === 416 && past.res.headers.get('Content-Range') === `bytes */${raw.size}`, 'past the end: 416 with the size');
    const suffix = await w.request('Game/Content/Paks/raw.ucas', { range: 'bytes=-10' });
    check(same(suffix.bytes, slice(orig('Game/Content/Paks/raw.ucas'), raw.size - 10, raw.size - 1)), 'suffix range: the last 10 bytes');
    const empty = await w.request('Engine/empty.ini', { range: 'bytes=0-0' });
    check(empty.res.status === 416 && empty.res.headers.get('Content-Range') === 'bytes */0', 'empty file: 416 */0 (the fetch backend reads it as empty)');
    const before = w.dataRequests().length;
    const probe = await w.request('Game/Content/Paks/big.ucas', { range: 'bytes=0-0' });
    const probeReq = w.dataRequests().slice(before);
    check(probe.res.status === 206 && probe.bytes.length === 1 && probe.bytes[0] === orig('Game/Content/Paks/big.ucas')[0] && probeReq.length === 1 && probeReq[0].range === 'bytes=0-0', `size probe bytes=0-0: one byte fetched (${probeReq.map((r) => r.range)})`);
    const slashes = await w.request(SCOPE + 'Engine//odd.bin', { range: 'bytes=0-9' });
    check(slashes.res && same(slashes.bytes, slice(orig('Engine/odd.bin'), 0, 9)), 'repeated slashes folded (the fetch backend asks for <dir>//<name>)');
    w.host.files.set(SCOPE + 'index.html', 'page');
    const unlisted = await w.request('index.html');
    check(unlisted.res && unlisted.res.status === 200 && w.host.log.at(-1).url === SCOPE + 'index.html' && !w.host.log.at(-1).range, 'an unlisted file goes to the network as it is');
    const cross = await w.request('https://elsewhere.test/x.js');
    check(cross.passthrough === true, 'another origin: not answered here');
  }
  // 8. reads that meet in a block share its download
  {
    const w = startWorker({ layout: L });
    const reads = await Promise.all([0, 100, 2000, 4000].map((a) => w.request('Game/Content/Paks/raw.ucas', { range: `bytes=${a}-${a + 50}` })));
    check(reads.every((r, k) => same(r.bytes, slice(orig('Game/Content/Paks/raw.ucas'), [0, 100, 2000, 4000][k], [0, 100, 2000, 4000][k] + 50))), 'concurrent reads: the bytes');
    // (the first read is a sliver for its own bytes; the others either join it or the block)
    check(w.dataRequests().length <= 4, `concurrent reads: ${w.dataRequests().length} requests for 4 reads`);
    const big = await Promise.all([0, 1, 2].map(() => w.request('Engine/odd.bin', { range: `bytes=0-${3 * BS}` })));
    const oddReqs = w.dataRequests().filter((r) => NAME(r.url).startsWith('odd.bin'));
    check(big.every((r) => same(r.bytes, slice(orig('Engine/odd.bin'), 0, 3 * BS))) && oddReqs.length === 2, `concurrent reads of the same blocks: one download (two pieces: ${oddReqs.map((x) => NAME(x.url) + ' ' + x.range).join('; ')})`);
  }
  // 9. a corrupt block is never used or stored; a host without ranges still works
  {
    const L2 = new Layout();
    const bytes = bytesOf('noise', 4 * BS, 11);
    L2.add('Engine/x.bin', bytes, { cuts: [2 * BS] });
    const files = new Map([[SCOPE + 'ondemand.json', JSON.stringify(L2.manifest())]]);
    for (const [u, b] of L2.host) files.set(SCOPE + u, b);
    const bad = mockHost(SCOPE, files, { corrupt: (u, b) => (u.endsWith('.p001') ? Object.assign(b.slice(), { [5]: b[5] ^ 255 }) : null) });
    const w = startWorker({ layout: L2, host: bad });
    const ok = await w.request('Engine/x.bin', { range: `bytes=0-${BS}` });
    check(same(ok.bytes, slice(bytes, 0, BS)), 'corrupt part elsewhere: a good part still reads');
    const r = await w.request('Engine/x.bin', { range: `bytes=${2 * BS}-${2 * BS + 1000}` });
    check(r.res && r.res.status === 502, `corrupt block: 502 (${r.res && r.res.status})`);
    check(w.posted.some((m) => m.type === 'log' && /RETRY .*CRC/.test(m.text)) && w.posted.some((m) => m.type === 'file-problem' && m.path === 'Engine/x.bin'), 'corrupt block: tried once more, then the page is told (file-problem)');
    const stored = [...(w.caches.stores.values().next().value || new Map()).keys()];
    check(stored.some((k) => k.endsWith('/0')) && !stored.some((k) => k.endsWith('/2')), 'corrupt block: not stored (block 0 is)');
    const plain = mockHost(SCOPE, files, { noRanges: true });
    const w2 = startWorker({ layout: L2, host: plain });
    const r2 = await w2.request('Engine/x.bin', { range: `bytes=${BS + 5}-${BS + 9}` });
    check(same(r2.bytes, slice(bytes, BS + 5, BS + 9)), 'a host that answers ranges with 200: the bytes still right');
    const gone = mockHost(SCOPE, files, { fail: (u) => u.endsWith('.p000') });
    const w3 = startWorker({ layout: L2, host: gone });
    const t3 = Date.now();
    const r3 = await w3.request('Engine/x.bin', { range: 'bytes=100-200' });
    const tries3 = gone.log.filter((x) => x.url.endsWith('.p000')).length;
    check(r3.error instanceof TypeError || (r3.error && /fetch/i.test(String(r3.error))), 'the network keeps failing: the read is a network error (the engine retries those)');
    check(tries3 >= 4 && Date.now() - t3 <= FAST.READ_BUDGET_MS + 150, `the network keeps failing: retried with growing pauses within the read's budget (${tries3} tries, ${Date.now() - t3} ms)`);
    const missing = new Map(files);
    missing.delete(SCOPE + 'Engine/x.bin.p001');
    const h4 = mockHost(SCOPE, missing);
    const w4 = startWorker({ layout: L2, host: h4 });
    const r4 = await w4.request('Engine/x.bin', { range: `bytes=${3 * BS}-${3 * BS + 1}` });
    check(r4.res && r4.res.status === 404 && h4.log.filter((x) => x.url.endsWith('.p001')).length === 1, 'a data file the host does not have: 404 at once, no retry (the engine reads it as a missing file)');
  }
  // 9b. transient failures (S0): a dropped connection or a 503 twice, then the bytes; a 429's Retry-After; a stalled body
  {
    const L5 = new Layout();
    const bytes = bytesOf('noise', 4 * BS, 41);
    L5.add('Engine/t.bin', bytes);
    const files = new Map([[SCOPE + 'ondemand.json', JSON.stringify(L5.manifest())]]);
    for (const [u, b] of L5.host) files.set(SCOPE + u, b);
    const base = mockHost(SCOPE, files);
    let n = 0;
    const flaky = { ...base, fetch: async (input, init = {}) => {
      if (String(input).includes('t.bin') && ++n <= 2) {
        if (n === 1) throw new TypeError('Failed to fetch');
        return new Response('busy', { status: 503 });
      }
      return base.fetch(input, init);
    } };
    const w = startWorker({ layout: L5, host: flaky });
    const r = await w.request('Engine/t.bin', { range: `bytes=10-${BS + 10}` });
    check(r.res && r.res.status === 206 && same(r.bytes, slice(bytes, 10, BS + 10)) && n === 3, `a dropped connection, then a 503: the third try reads the bytes (${n} tries)`);
    check(w.posted.filter((m) => m.type === 'log' && /^SW OD RETRY Engine\/t\.bin .* in \d/.test(m.text)).length === 2, 'retries are logged with their pause');
    // 429 with Retry-After (seconds): the pause is at least what the host asked for
    let m = 0, firstAt = 0, againAt = 0;
    const limited = { ...base, fetch: async (input, init = {}) => {
      if (String(input).includes('t.bin')) {
        if (++m === 1) { firstAt = Date.now(); return new Response('slow down', { status: 429, headers: { 'Retry-After': '0' } }); }
        againAt = againAt || Date.now();
      }
      return base.fetch(input, init);
    } };
    const tuneAfter = { ...FAST, RETRY_BASE_MS: 1 };
    const w2 = startWorker({ layout: L5, host: limited, tune: tuneAfter });
    const r2 = await w2.request('Engine/t.bin', { range: 'bytes=0-9' });
    check(r2.res && r2.res.status === 206 && m === 2, `429: tried again (${m} tries)`);
    let k = 0, firstAt2 = 0, againAt2 = 0;
    const limited2 = { ...base, fetch: async (input, init = {}) => {
      if (String(input).includes('t.bin')) {
        if (++k === 1) { firstAt2 = Date.now(); return new Response('slow down', { status: 503, headers: { 'Retry-After': new Date(Date.now() + 1200).toUTCString() } }); }
        againAt2 = againAt2 || Date.now();
      }
      return base.fetch(input, init);
    } };
    // (a read budget well above the cap: on a loaded machine the first try alone can take most of FAST's 250 ms, which ended the
    // read without a second try)
    const w3 = startWorker({ layout: L5, host: limited2, tune: { ...FAST, RETRY_AFTER_MAX_MS: 150, READ_BUDGET_MS: 2000 } });
    await w3.request('Engine/t.bin', { range: 'bytes=0-9' });
    check(k === 2 && againAt2 - firstAt2 >= 140, `503 with a Retry-After date: the pause follows it, capped (${againAt2 - firstAt2} ms)`);
    // a body that stops arriving: the run is stopped as stalled and tried again
    let s = 0;
    const stalls = { ...base, fetch: async (input, init = {}) => {
      if (String(input).includes('t.bin') && ++s === 1) {
        const signal = init.signal;
        const body = new ReadableStream({ start(c) { c.enqueue(new Uint8Array(10)); if (signal) signal.addEventListener('abort', () => c.error(new DOMException('aborted', 'AbortError'))); } });
        return new Response(body, { status: 206, headers: { 'Content-Range': `bytes 0-${2 * BS - 1}/${bytes.length}` } });
      }
      return base.fetch(input, init);
    } };
    const w4 = startWorker({ layout: L5, host: stalls });
    const t4 = Date.now();
    const r4 = await w4.request('Engine/t.bin', { range: `bytes=0-${2 * BS - 1}` });
    check(r4.res && r4.res.status === 206 && same(r4.bytes, slice(bytes, 0, 2 * BS - 1)) && s === 2, `a stalled body: stopped and tried again (${s} tries, ${Date.now() - t4} ms)`);
    check(w4.posted.some((x) => x.type === 'log' && /RETRY .*stalled/.test(x.text)), 'a stalled body: the retry says it stalled');
  }
  // 10. data on another origin (a host pinned by commit sha)
  {
    const L3 = new Layout('https://raw.example.test/owner/repo/0123abcd/data/');
    const bytes = bytesOf('text', 3 * BS, 12);
    L3.add('Engine/remote.bin', bytes, { z: true });
    const w = startWorker({ layout: L3 });
    const r = await w.request('Engine/remote.bin', { range: `bytes=${BS}-${BS + 9}` });
    const req = w.dataRequests()[0];
    check(same(r.bytes, slice(bytes, BS, BS + 9)) && req.url === 'https://raw.example.test/owner/repo/0123abcd/data/Engine/remote.bin.odz'
      && req.init.mode === 'cors' && req.init.credentials === 'omit', `another origin: ${req && req.url}`);
    check(r.res.headers.get('Cross-Origin-Resource-Policy') === 'cross-origin' && r.res.headers.get('Cross-Origin-Embedder-Policy') === 'require-corp', 'answers carry CORP and COEP');
  }
  // 11. a page bound to the previous build reads that build's layout
  {
    const prev = new Layout();
    prev.add('Engine/v.bin', bytesOf('noise', BS, 20));
    const next = new Layout();
    next.add('Engine/v.bin', bytesOf('noise', BS, 21));
    const files = new Map([[SCOPE + 'ondemand.json', JSON.stringify({ ...prev.manifest(), id: 'prev' })]]);
    for (const [u, b] of prev.host) files.set(SCOPE + u, b);
    const host = mockHost(SCOPE, files);
    const w = startWorker({ layout: prev, host });
    await w.message({ type: 'bind', files: [{ url: 'Engine/v.bin', size: BS, sha1: prev.files['Engine/v.bin'].sha1 }] });
    await w.request('Engine/v.bin', { range: 'bytes=0-0' });
    // the deploy: a new list and new data at new names (as a host pinned by sha would have them)
    host.files.set(SCOPE + 'ondemand.json', JSON.stringify({ ...next.manifest(), id: 'next', data: next.manifest().data.map((d) => ({ ...d, url: 'v2/' + d.url })) }));
    for (const [u, b] of next.host) host.files.set(SCOPE + 'v2/' + u, b);
    for (const fn of w.listeners.fetch) fn({ request: { url: SCOPE, method: 'GET', headers: new Headers(), mode: 'navigate', destination: 'document' }, clientId: '', respondWith() {}, waitUntil() {} });
    const old = await w.request('Engine/v.bin', { range: 'bytes=0-99' });
    check(same(old.bytes, slice(prev.originals.get('Engine/v.bin'), 0, 99)), 'after a deploy: the bound page still reads its own build');
    await w.message({ type: 'bind', files: [{ url: 'Engine/v.bin', size: BS, sha1: next.files['Engine/v.bin'].sha1 }] });
    const now = await w.request('Engine/v.bin', { range: 'bytes=0-99' });
    check(same(now.bytes, slice(next.originals.get('Engine/v.bin'), 0, 99)), 'after a deploy: a page bound to the new build reads the new bytes');
  }
  // 12. read-ahead: a reader going through a loose file in order waits for one request per window, not one per block
  {
    const L4 = new Layout();
    const seqBytes = bytesOf('noise', 30 * BS + 17, 30);
    const e = L4.add('Engine/seq.pca', seqBytes, { cuts: [11 * BS] });
    e.ra = 8;
    const jumpy = L4.add('Engine/jumpy.pca', bytesOf('noise', 30 * BS, 31));
    jumpy.ra = 8;
    L4.add('Game/Content/Paks/c.ucas', bytesOf('noise', 12 * BS, 32));   // no "ra": a container
    const w = startWorker({ layout: L4 });
    let ok = true;
    for (let i = 0; i <= 30; i++) {
      const a = i * BS, b = Math.min(seqBytes.length - 1, a + BS - 1);
      const r = await w.request('Engine/seq.pca', { range: `bytes=${a}-${b}` });
      if (!same(r.bytes, slice(seqBytes, a, b))) { ok = false; break; }
    }
    const seqReqs = w.dataRequests().filter((r) => NAME(r.url).startsWith('seq.pca'));
    const st = w.exposed.stats;
    check(ok, 'read-ahead: 31 reads in order read back right');
    check(seqReqs.length <= 10, `read-ahead: ${seqReqs.length} requests for 31 reads in order (${seqReqs.map((r) => NAME(r.url) + ' ' + r.range).join('; ')})`);
    check(st.aheadBlocks > 0 && st.aheadUsed === st.aheadBlocks, `read-ahead: every block read ahead was then read (${st.aheadUsed} of ${st.aheadBlocks})`);
    check(seqReqs.every((r) => { const m = /bytes=(\d+)-(\d+)/.exec(r.range || ''); return !m || Number(m[2]) < (NAME(r.url).endsWith('p000') ? 11 * BS : seqBytes.length - 11 * BS); }), 'read-ahead: never past the file\'s end');
    const before = w.dataRequests().length;
    for (const i of [0, 10, 20, 5]) await w.request('Engine/jumpy.pca', { range: `bytes=${i * BS}-${i * BS + BS - 1}` });
    const jr = w.dataRequests().slice(before);
    check(jr.length === 4 && jr.every((r) => { const m = /bytes=(\d+)-(\d+)/.exec(r.range); return Number(m[2]) - Number(m[1]) + 1 === BS; }), `read-ahead: reads out of order fetch their own block only (${jr.map((r) => r.range).join('; ')})`);
    const before2 = w.dataRequests().length;
    for (let i = 0; i < 6; i++) await w.request('Game/Content/Paks/c.ucas', { range: `bytes=${i * BS}-${i * BS + BS - 1}` });
    check(w.dataRequests().length - before2 === 6, 'read-ahead: none for a container (no "ra"), even read in order');
    // the worker's CRC (eight bytes a step) against zlib's, every length from 0 to 40 and a few large ones, at odd offsets
    if (zcrc32) {
      const src = bytesOf('noise', 1 << 20, 77);
      let crcOk = true;
      for (const n of [...Array(41).keys(), 1000, 4093, 65536, 1 << 20]) {
        for (const off of n < (1 << 20) ? [0, 3] : [0]) {
          const v = src.subarray(off, off + n);
          if (w.exposed.crc32(v) !== crcOf(v)) { crcOk = false; console.log(`crc32 differs: length ${n} offset ${off}`); }
        }
      }
      check(crcOk, 'crc32: the same as zlib for every length tried');
    }
  }
  // 13. the start-up record (in the order of first read, until the game's mark) and a list's start-up set (loaded in that order
  // once the module is in, behind any game prefetch)
  {
    const w = startWorker({ layout: L });
    await w.request('Game/Content/Paks/raw.ucas', { range: `bytes=${2 * BS}-${3 * BS + 5}` });
    await w.request('Engine/odd.bin', { range: `bytes=0-${BS - 1}` });
    await w.request('Game/Binaries/Wasm/Game.wasm');   // the page's own whole read: not part of the record
    await w.message({ type: 'prefetch-late' });
    await w.request('Game/Content/Paks/raw.ucas', { range: `bytes=0-${BS - 1}` });   // after ready, before the game's mark
    await w.message({ type: 'mwh-startup-mark' });
    await w.request('Engine/odd.bin', { range: `bytes=${4 * BS}-${4 * BS + 1}` });   // after the mark: not recorded
    const lines = w.posted.filter((m) => m.type === 'log' && m.text.startsWith('SW OD STARTUP {'));
    const rec = lines.length ? JSON.parse(lines.at(-1).text.slice('SW OD STARTUP '.length)) : {};
    check(lines.length === 2 && JSON.stringify(rec['Game/Content/Paks/raw.ucas']?.blocks) === '[[0,0],[2,3]]' && JSON.stringify(rec['Engine/odd.bin']?.blocks) === '[[0,0]]'
      && !rec['Game/Binaries/Wasm/Game.wasm'] && rec['Engine/odd.bin'].sha1 === L.files['Engine/odd.bin'].sha1, 'start-up record: the blocks read until the game\'s mark, per file: ' + (lines.length ? lines.at(-1).text.slice(0, 200) : 'none'));
    check(JSON.stringify(rec.__order) === JSON.stringify([['Game/Content/Paks/raw.ucas', 2, 3], ['Engine/odd.bin', 0, 0], ['Game/Content/Paks/raw.ucas', 0, 0]]),
      'start-up record: the order of first read ' + JSON.stringify(rec.__order));
    const withSet = { ...L.manifest(), startup: [['Engine/odd.bin', 0, 1], ['Game/Content/Paks/raw.ucas', 2, 7]],
      groups: { '/G/P': [['Game/Content/Paks/big.ucas', 0, BS]] } };
    const w2 = startWorker({ layout: L, manifestText: JSON.stringify(withSet) });
    await w2.message({ type: 'bind', files: [] });
    await w2.message({ type: 'prefetch' });
    check(w2.dataRequests().length === 0, 'start-up set: nothing loads at the page\'s prefetch (the module comes first)');
    // a game prefetch asked for while the set is queued goes first (the set has the lowest priority)
    const tier = w2.message({ type: 'prefetch-tier', tier: 'desktop' });
    const pick = w2.message({ type: 'mwh-prefetch', id: 21, spec: { groups: ['/G/P'] }, priority: 0 });
    await Promise.all([tier, pick]);
    const sr = w2.dataRequests().map((r) => NAME(r.url) + ' ' + r.range);
    const at = (x) => sr.indexOf(x);
    const o1 = at(`odd.bin.p000 bytes=0-${2 * BS - 1}`), o2 = at(`raw.ucas bytes=${2 * BS}-${6 * BS - 1}`), o3 = at(`raw.ucas bytes=${6 * BS}-${8 * BS - 1}`);
    check(sr.length === 4 && o1 >= 0 && o1 < o2 && o2 < o3 && sr.some((x) => x.startsWith('big.ucas.p000')),
      `start-up set: in its order, in runs of at most 4 blocks, a game prefetch beside it (${sr.join('; ')})`);
    const n2 = w2.dataRequests().length;
    const r = await w2.request('Game/Content/Paks/raw.ucas', { range: `bytes=${3 * BS}-${4 * BS}` });
    check(same(r.bytes, slice(orig('Game/Content/Paks/raw.ucas'), 3 * BS, 4 * BS)) && w2.dataRequests().length === n2, 'start-up set: a later read is answered from it');
    // the module's whole read starts it (no prefetch-tier needed)
    const later = { ...L.manifest(), startup: [['Game/Content/Paks/raw.ucas', 2, 3]] };
    const w3 = startWorker({ layout: L, manifestText: JSON.stringify(later) });
    await w3.request('Game/Binaries/Wasm/Game.wasm');
    await new Promise((res) => setTimeout(res, 50));
    check(w3.dataRequests().some((x) => NAME(x.url) === 'raw.ucas' && x.range === `bytes=${2 * BS}-${4 * BS - 1}`), 'start-up set: it loads once the module is in');
  }
  // 15. the game's prefetch: a group's blocks (and whole files by prefix) fetched ahead, then read without a request; progress,
  // the end, a failure of its own download, a let-go job's downloads stopped, an unknown group
  {
    const withGroups = (extra) => JSON.stringify({ ...L.manifest(), groups: {
      '/Game/Grooms/Hair/A': [['Game/Content/Paks/raw.ucas', 2 * BS + 10, 3 * BS]],          // blocks 2-5
      '/Game/Grooms/Hair/A/Textures': [['Game/Content/Paks/raw.ucas', 8 * BS, 100]],          // block 8
      '/Game/Grooms/Hair/AB': [['Game/Content/Paks/raw.ucas', 0, 10]],                        // block 0 (not under A/)
      '/Game/Clothing/Outfit/Cloth/bodyShapeB/Meshes': [['Game/Content/Paks/big.ucas', 0, BS]],
      ...(extra || {}) } });
    const w = startWorker({ layout: L, manifestText: withGroups() });
    await w.message({ type: 'mwh-hello' });
    const hello = w.posted.find((m) => m.type === 'mwh-hello');
    check(hello && hello.prefetch === 1 && hello.groups === 4, `prefetch: the worker answers the game's hello (${JSON.stringify(hello)})`);
    await w.message({ type: 'mwh-prefetch', id: 7, spec: { groups: ['/Game/Grooms/Hair/A'] }, priority: 1, label: 'hair A' });
    const end = w.posted.filter((m) => m.type === 'mwh-prefetch' && m.id === 7).pop();
    const ranges = w.dataRequests().map((x) => x.range).sort();
    check(end && end.state === 'done' && end.total === 5 * BS && end.loaded === 5 * BS, `prefetch: done, every byte of blocks 2-5 and 8 (${JSON.stringify(end)})`);
    check(ranges.length === 2 && ranges.includes(`bytes=${2 * BS}-${6 * BS - 1}`) && ranges.includes(`bytes=${8 * BS}-${9 * BS - 1}`),
      `prefetch: one request per run of blocks, nothing outside the folder (${ranges})`);
    check(end && end.paths.length === 1 && end.paths[0] === 'Game/Content/Paks/raw.ucas', 'prefetch: the files it read are named');
    const n = w.dataRequests().length;
    const r = await w.request('Game/Content/Paks/raw.ucas', { range: `bytes=${2 * BS + 10}-${6 * BS - 1}` });
    check(same(r.bytes, slice(orig('Game/Content/Paks/raw.ucas'), 2 * BS + 10, 6 * BS - 1)) && w.dataRequests().length === n, 'prefetch: the later read is answered without a request');
    // again: everything is here, nothing fetched
    await w.message({ type: 'mwh-prefetch', id: 8, spec: { groups: ['/Game/Grooms/Hair/A'] }, priority: 1 });
    const again = w.posted.filter((m) => m.type === 'mwh-prefetch' && m.id === 8).pop();
    check(again && again.state === 'done' && w.dataRequests().length === n, 'prefetch again: done from the store, no request');
    // components in order; whole files by prefix; an unknown group
    await w.message({ type: 'mwh-prefetch', id: 9, spec: { groups: [['Outfit', 'bodyShapeB']], files: ['Engine/model'] }, priority: 2 });
    const comp = w.posted.filter((m) => m.type === 'mwh-prefetch' && m.id === 9).pop();
    check(comp && comp.state === 'done' && comp.paths.includes('Game/Content/Paks/big.ucas') && comp.paths.includes('Engine/model.dna')
      && comp.total === BS + L.files['Engine/model.dna'].size, `prefetch: path components and file prefixes (${JSON.stringify(comp)})`);
    const blocksOf = (spec) => { const m = new Map(); for (const [Lx, s] of w.exposed.prefetchBlocks(w.exposed.indexManifest(JSON.parse(withGroups())), spec)) m.set(Lx.path, [...s].sort((a, b) => a - b).join(',')); return m; };
    check(blocksOf({ groups: ['/Game/Grooms/Hair/A'], except: ['Textures'] }).get('Game/Content/Paks/raw.ucas') === '2,3,4,5', 'prefetch: "except" leaves a group out');
    check(blocksOf({ groups: ['/Game/Grooms/Hair/A'], only: ['Textures'] }).get('Game/Content/Paks/raw.ucas') === '8', 'prefetch: "only" keeps those groups');
    check(blocksOf({ groups: ['=/Game/Grooms/Hair'] }).get('Game/Content/Paks/raw.ucas') === '0,2,3,4,5', 'prefetch: "=folder" is that folder\'s groups, not below');
    await w.message({ type: 'mwh-prefetch', id: 10, spec: { groups: ['/Game/Nothing'] }, priority: 0 });
    const none = w.posted.filter((m) => m.type === 'mwh-prefetch' && m.id === 10).pop();
    check(none && none.state === 'none', 'prefetch: an unknown group ends at once (none)');
  }
  {
    // its own download refused: failed, with the file; another file's failure is not its
    const files = new Map();
    const layoutText = JSON.stringify({ ...L.manifest(), groups: { '/G/A': [['Game/Content/Paks/raw.ucas', 0, 2 * BS]] } });
    files.set(SCOPE + 'ondemand.json', layoutText);
    for (const [url, bytes] of L.host) files.set(new URL(url, SCOPE).href, bytes);
    const host = mockHost(SCOPE, files, { fail: (url) => url.endsWith('raw.ucas') });
    const w = startWorker({ layout: L, host });
    await w.message({ type: 'mwh-prefetch', id: 11, spec: { groups: ['/G/A'] }, priority: 0 });
    const end = w.posted.filter((m) => m.type === 'mwh-prefetch' && m.id === 11).pop();
    check(end && end.state === 'failed' && end.path === 'Game/Content/Paks/raw.ucas', `prefetch: its refused download fails it, naming the file (${JSON.stringify(end)})`);
    const tries = w.host.log.filter((x) => x.url.endsWith('raw.ucas')).length;
    check(tries >= 5, `prefetch: tried again and again within its budget before failing (${tries} tries)`);
    check(w.posted.some((m) => m.type === 'mwh-data-failed' && m.path === 'Game/Content/Paks/raw.ucas'), 'prefetch: the pages hear which file failed');
  }
  {
    // let go: its downloads stop (the host answers slowly; the cancel comes while the first run is on its way)
    const files = new Map();
    files.set(SCOPE + 'ondemand.json', JSON.stringify({ ...L.manifest(), groups: { '/G/B': [['Game/Content/Paks/raw.ucas', 0, 10 * BS]] } }));
    for (const [url, bytes] of L.host) files.set(new URL(url, SCOPE).href, bytes);
    const base = mockHost(SCOPE, files);
    let seen = 0;
    const slow = { ...base, fetch: async (input, init = {}) => {
      if (String(input).includes('raw.ucas')) {
        seen++;
        await new Promise((r, j) => { const t = setTimeout(r, 200); if (init.signal) init.signal.addEventListener('abort', () => { clearTimeout(t); j(new DOMException('aborted', 'AbortError')); }); });
      }
      return base.fetch(input, init);
    } };
    const w = startWorker({ layout: L, host: slow });
    const started = w.message({ type: 'mwh-prefetch', id: 12, spec: { groups: ['/G/B'] }, priority: 0 });
    await new Promise((r) => setTimeout(r, 50));
    await w.message({ type: 'mwh-prefetch-cancel', id: 12 });
    await started;
    const end = w.posted.filter((m) => m.type === 'mwh-prefetch' && m.id === 12).pop();
    check(end && end.state === 'cancelled' && seen === 1 && !w.posted.some((m) => m.type === 'mwh-data-failed'),
      `prefetch let go: cancelled, its download stopped, no failure reported (${JSON.stringify(end)}, ${seen} request(s))`);
  }
  {
    // a queued run moves up: four slow runs fill every prefetch slot; a low job's run and a middle job's run wait. A job of a
    // better priority that needs the low job's blocks lifts that run above the middle one; an engine read of a queued block
    // starts its run at once, beside the four
    const groups = { '/G/F0': [['Game/Content/Paks/raw.ucas', 0, 10]], '/G/F2': [['Game/Content/Paks/raw.ucas', 2 * BS, 10]],
      '/G/F4': [['Game/Content/Paks/raw.ucas', 4 * BS, 10]], '/G/F6': [['Game/Content/Paks/raw.ucas', 6 * BS, 10]],
      '/G/Low': [['Game/Content/Paks/big.ucas', 0, 10]], '/G/Mid': [['Game/Content/Paks/raw.ucas', 8 * BS, 10]],
      '/G/Low2': [['Engine/odd.bin', 0, 10]], '/G/Mid2': [['Game/Content/Paks/big.ucas', 7 * BS, 10]] };
    const files = new Map();
    files.set(SCOPE + 'ondemand.json', JSON.stringify({ ...L.manifest(), groups }));
    for (const [url, bytes] of L.host) files.set(new URL(url, SCOPE).href, bytes);
    const base = mockHost(SCOPE, files);
    let release;
    const gate = new Promise((r) => { release = r; });
    const order = [];
    const gated = { ...base, fetch: async (input, init = {}) => {
      const u = String(input), range = init.headers && init.headers.Range;
      if (!u.endsWith('/ondemand.json')) order.push(NAME(u) + ' ' + range);
      if (u.includes('raw.ucas') && [0, 2, 4, 6].some((b) => range && range.startsWith(`bytes=${b * BS}-`))) await gate;
      return base.fetch(input, init);
    } };
    const slowTune = { ...FAST, STALL_RUN_MS: 5000, STALL_QUIET_MS: 5000, STALL_HARD_MS: 10000, PREFETCH_BUDGET_MS: 10000 };
    const w = startWorker({ layout: L, host: gated, tune: slowTune });
    const tick = () => new Promise((r) => setTimeout(r, 30));
    const jobs = ['/G/F0', '/G/F2', '/G/F4', '/G/F6'].map((g, k) => w.message({ type: 'mwh-prefetch', id: 30 + k, spec: { groups: [g] }, priority: 0 }));
    await tick();
    jobs.push(w.message({ type: 'mwh-prefetch', id: 40, spec: { groups: ['/G/Low'] }, priority: 20 }));
    await tick();
    jobs.push(w.message({ type: 'mwh-prefetch', id: 41, spec: { groups: ['/G/Mid'] }, priority: 5 }));
    await tick();
    jobs.push(w.message({ type: 'mwh-prefetch', id: 42, spec: { groups: ['/G/Low'] }, priority: 1 }));
    await tick();
    check(order.length === 4, `queued runs: four slow runs fill the slots, the others wait (${order.join('; ')})`);
    // (two more queued runs for the engine read below, queued while the slots are still full)
    jobs.push(w.message({ type: 'mwh-prefetch', id: 43, spec: { groups: ['/G/Low2'] }, priority: 20 }));
    jobs.push(w.message({ type: 'mwh-prefetch', id: 44, spec: { groups: ['/G/Mid2'] }, priority: 5 }));
    await tick();
    const read = w.request('Engine/odd.bin', { range: 'bytes=0-9' });
    await tick();
    check(order.length === 5 && order[4].startsWith('odd.bin'), `queued runs: an engine read of a queued block starts its run at once (${order.slice(4).join('; ')})`);
    release();
    await Promise.all(jobs);
    await read;
    const big = order.findIndex((x) => x.startsWith('big.ucas.p000') && x.includes(' bytes=0-'));
    const mid = order.findIndex((x) => x.startsWith('raw.ucas') && x.includes(` bytes=${8 * BS}-`));
    check(big > 0 && mid > 0 && big < mid, `queued runs: the low job's run, needed by a better job, goes before the middle job's (${order.slice(4).join('; ')})`);
    const ends = [40, 41, 42, 43, 44].map((id) => (w.posted.filter((m) => m.type === 'mwh-prefetch' && m.id === id).pop() || {}).state);
    check(ends.every((s) => s === 'done'), `queued runs: every job done (${ends.join(', ')})`);
  }
  {
    // a job that waits for blocks another job has on their way: that job fails (the host refuses for a while), so the waiting
    // job fetches them itself and ends done with every byte (it used to end "done" with the bytes missing)
    const files = new Map();
    files.set(SCOPE + 'ondemand.json', JSON.stringify({ ...L.manifest(), groups: { '/G/W': [['Game/Content/Paks/raw.ucas', 0, 3 * BS]] } }));
    for (const [url, bytes] of L.host) files.set(new URL(url, SCOPE).href, bytes);
    const healAt = Date.now() + 600;   // (after the first job's budget, inside the second's)
    const host = mockHost(SCOPE, files, { fail: (url) => url.includes('raw.ucas') && Date.now() < healAt });
    const w = startWorker({ layout: L, host, tune: { ...FAST, PREFETCH_BUDGET_MS: 400 } });
    const a = w.message({ type: 'mwh-prefetch', id: 50, spec: { groups: ['/G/W'] }, priority: 20 });
    await new Promise((r) => setTimeout(r, 30));
    const b = w.message({ type: 'mwh-prefetch', id: 51, spec: { groups: ['/G/W'] }, priority: 1 });
    await Promise.all([a, b]);
    const endA = w.posted.filter((m) => m.type === 'mwh-prefetch' && m.id === 50).pop();
    const endB = w.posted.filter((m) => m.type === 'mwh-prefetch' && m.id === 51).pop();
    const startB = w.posted.find((m) => m.type === 'log' && m.text.includes('PREFETCH start 51'));
    check(endA && endA.state === 'failed' && endB && (endB.state === 'failed' || endB.loaded === endB.total) && endB.state !== 'none'
      && startB && startB.text.includes('in 0 run(s)'),
      `waited blocks: the job they came from failed, the waiting job fetched them itself (${JSON.stringify(endA)}; ${JSON.stringify(endB)})`);
    check(endB && endB.state === 'done' && endB.loaded === endB.total, `waited blocks: the waiting job ends done with every byte (${JSON.stringify(endB)})`);
  }
  // 14. the mapping itself
  {
    const w = startWorker({ layout: L });
    const { layoutOf, mapSpan } = w.exposed;
    const data = [{ url: 'a', size: 100 }, { url: 'b', size: 50 }, { url: 'c', size: 1000 }];
    const Lx = layoutOf('x', { size: 120, sha1: 'a'.repeat(40), bs: 50, crc: '0'.repeat(24), segs: [[0, 30, 70], [1, 0, 50]] }, data);
    const span = (s, e) => mapSpan(Lx, s, e).map((p) => `${p.data.url}:${p.from}-${p.to}`).join(' ');
    check(span(0, 120) === 'a:30-100 b:0-50', 'mapSpan: the whole file over two data files: ' + span(0, 120));
    check(span(60, 80) === 'a:90-100 b:0-10', 'mapSpan: across the boundary: ' + span(60, 80));
    check(span(70, 71) === 'b:0-1' && span(69, 70) === 'a:99-100', 'mapSpan: the bytes on each side of the boundary');
    let threw = false;
    try { layoutOf('y', { size: 120, sha1: 'a'.repeat(40), bs: 50, crc: '0'.repeat(24), segs: [[0, 30, 70], [1, 0, 49]] }, data); } catch (e) { threw = true; }
    check(threw, 'layoutOf refuses segments that do not cover the stored bytes');
    threw = false;
    try { layoutOf('y', { size: 120, sha1: 'a'.repeat(40), bs: 50, crc: '0'.repeat(24), segs: [[1, 10, 50], [0, 0, 70]] }, data); } catch (e) { threw = true; }
    check(threw, 'layoutOf refuses a segment past its data file\'s end');
  }
}

// --- a real build ----------------------------------------------------------------------------------------------------------
async function published(folder, stage, reads) {
  const manifest = JSON.parse(readFileSync(path.join(folder, 'ondemand.json'), 'utf8'));
  if (manifest.base && /^[a-z]+:/i.test(manifest.base)) throw new Error('--published needs a build whose data is beside the page (base "")');
  const read = (url) => {
    if (!url.startsWith(SCOPE)) return null;
    const rel = decodeURIComponent(url.slice(SCOPE.length));
    if (rel === 'ondemand.json') return JSON.stringify(manifest);
    const p = path.join(folder, rel);
    try { statSync(p); } catch (e) { return null; }
    return new Uint8Array(readFileSync(p));
  };
  const cacheOfData = new Map();
  const host = mockHost(SCOPE, new Map(), { read: (url) => { if (!cacheOfData.has(url)) { cacheOfData.set(url, read(url)); } return cacheOfData.get(url); } });
  const w = startWorker({ host });
  let n = 0;
  const started = Date.now();
  for (const [url, f] of Object.entries(manifest.files)) {
    const whole = await w.request(url);
    const ok = whole.res && whole.res.status === 200 && whole.bytes.length === f.size && sha1(whole.bytes) === f.sha1;
    check(ok, `published: ${url} reads whole to its sha1`);
    let original = null;
    if (stage) {
      const p = path.join(stage, url);
      original = new Uint8Array(readFileSync(p));
      check(same(original, whole.bytes), `published: ${url} equals the stage's file`);
    }
    const ref = original || whole.bytes;
    let x = n * 7919 + 1;
    for (let k = 0; k < reads && f.size > 0; k++) {
      x = (x * 1103515245 + 12345) >>> 0;
      const a = x % f.size;
      x = (x * 1103515245 + 12345) >>> 0;
      const b = Math.min(f.size - 1, a + (x % (3 << 20)));
      const fresh = k % 4 === 0 ? startWorker({ host }) : w;   // some from a worker with nothing in memory or stored
      const r = await fresh.request(url, { range: `bytes=${a}-${b}` });
      if (!(r.res && r.res.status === 206 && same(r.bytes, ref.subarray(a, b + 1)))) { check(false, `published: ${url} bytes=${a}-${b}`); break; }
      passes++;
    }
    n++;
    cacheOfData.clear();
  }
  console.log(`published: ${n} files read through the worker in ${((Date.now() - started) / 1000).toFixed(1)} s`);
}

// The page's own lock (sw_ondemand.js, 'mwh-page-lock'): asked for while the page says it lives, until it is granted (the page is gone: closed,
// or evicted from the back/forward cache by the asking). A fake lock manager: held for the first asks, then free.
async function pageLock() {
  const w = startWorker({ host: mockHost(SCOPE, new Map()), tune: Object.assign({}, FAST, { PAGE_LOCK_ASK_MS: 20, PAGE_LOCK_WATCH_MS: 400 }) });
  let asks = 0, heldFor = 3, granted = 0;
  w.self.navigator = { locks: { request: (name, options, callback) => new Promise((resolve, reject) => {
    asks++;
    if (asks > heldFor) { granted++; resolve(callback({ name })); return; }
    options.signal.addEventListener('abort', () => reject(new Error('aborted')));
  }) } };
  await w.message({ type: 'mwh-page-lock', name: 'mwh-page-abc123' });
  check(asks === 4 && granted === 1, `page lock: asked until it is free (${asks} asks, ${granted} granted)`);
  await w.message({ type: 'mwh-page-lock', name: 'not a lock of ours' });
  check(asks === 4, 'page lock: a name that is not a page lock is not asked for');
  heldFor = 1e9;
  const started = Date.now();
  await w.message({ type: 'mwh-page-lock', name: 'mwh-page-abc124' });
  check(Date.now() - started >= 380 && asks > 8, `page lock: a living page's lock is asked for until the watch ends (${Date.now() - started} ms, ${asks - 4} asks)`);
}

const argv = process.argv.slice(2);
const opt = (name) => { const i = argv.indexOf(name); return i >= 0 ? argv[i + 1] : null; };
await synthetic();
await pageLock();
if (opt('--published')) await published(opt('--published'), opt('--stage'), Number(opt('--reads') || 40));
console.log(`${failures ? 'FAILED' : 'OK'}: ${passes} checks passed, ${failures} failed`);
process.exit(failures ? 1 : 0);
