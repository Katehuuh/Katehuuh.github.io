// Unit test of the page's own scripts in Node (18+; no packages): mwh-cover.js (whose bar the visitor sees), mwh-storage.js (what a visit
// writes, what the data worker is told) and mwh-gpu.js (the record of a lost GPU), each run against a small mock of the page.
//
//   node Web/test_page_scripts.mjs
import { readFileSync } from 'node:fs';
import { fileURLToPath } from 'node:url';
import path from 'node:path';

const HERE = path.dirname(fileURLToPath(import.meta.url));
const code = (name) => readFileSync(path.join(HERE, name), 'utf8');
let failures = 0, passes = 0;
function check(ok, what) {
  if (ok) { passes++; return; }
  failures++;
  console.log('FAIL ' + what);
}
// lets every promise that can settle do so (nothing here waits for real time)
const settle = async () => { for (let k = 0; k < 40; k++) await Promise.resolve(); await new Promise((r) => setImmediate(r)); };

// A clock the test moves: setTimeout, setInterval and performance.now of one page
class Clock {
  constructor() { this.now = 0; this.timers = new Map(); this.next = 1; }
  add(fn, ms, every) { const id = this.next++; this.timers.set(id, { fn, at: this.now + ms, every: every ? ms : 0 }); return id; }
  async run(ms) {
    const end = this.now + ms;
    for (;;) {
      let first = null;
      for (const [id, t] of this.timers) if (t.at <= end && (!first || t.at < first[1].at)) first = [id, t];
      if (!first) break;
      const [id, t] = first;
      this.now = Math.max(this.now, t.at);
      if (t.every) t.at += t.every; else this.timers.delete(id);
      t.fn();
      await settle();
    }
    this.now = end;
  }
}
class Element {
  constructor(tag, doc) { this.tag = tag; this.doc = doc; this.children = []; this.style = {}; this.dataset = {}; this.attributes = {}; this.hidden = false; this.text = '';
    this.classes = new Set(); this.classList = { add: (c) => this.classes.add(c), remove: (c) => this.classes.delete(c), contains: (c) => this.classes.has(c) }; }
  set textContent(t) { this.text = t; this.children = []; }
  get textContent() { return this.text + this.children.map((c) => c.textContent).join(''); }
  setAttribute(n, v) { this.attributes[n] = v; }
  append(...list) { for (const c of list) { c.parentNode = this; this.children.push(c); } }
  appendChild(c) { this.append(c); return c; }
  remove() { if (this.parentNode) this.parentNode.children = this.parentNode.children.filter((c) => c !== this); }
  focus() {}
  all() { return [this, ...this.children.flatMap((c) => c.all())]; }
}
class Storage {
  setItem(k, v) { Object.defineProperty(this, k, { value: String(v), enumerable: true, configurable: true, writable: true }); }
  getItem(k) { return Object.prototype.hasOwnProperty.call(this, k) ? this[k] : null; }
  removeItem(k) { delete this[k]; }
}
const LINK = 'https://game.test/app/index.html';
// A page: its window, and run(name) to load one of its scripts into it. stores: Cache Storage (Map name -> Map url -> size)
function page({ search = '', stores = new Map(), local = {}, session = {}, controller = null, stock } = {}) {
  const clock = new Clock();
  const listeners = {}, workerListeners = {}, posted = [];
  const doc = {
    documentElement: new Element('html'), head: new Element('head'), body: new Element('body'),
    createElement: (tag) => new Element(tag), addEventListener() {}, visibilityState: 'visible',
    getElementById(id) { return [doc.documentElement, doc.head, doc.body].flatMap((e) => e.all()).find((e) => e.id === id) || null; },
  };
  for (const id of ['cover', 'loader', 'bar', 'progressbar', 'progress-text', 'steps']) { const e = new Element('div'); e.id = id; doc.body.append(e); }
  // (every page has its own classes: the scripts change their prototypes)
  class PageStorage extends Storage {}
  PageStorage.prototype.setItem = Storage.prototype.setItem;
  PageStorage.prototype.getItem = Storage.prototype.getItem;
  PageStorage.prototype.removeItem = Storage.prototype.removeItem;
  class ServiceWorker { postMessage(m) { posted.push(m); } }
  const localStorage = new PageStorage(), sessionStorage = new PageStorage();
  for (const [k, v] of Object.entries(local)) localStorage.setItem(k, v);
  for (const [k, v] of Object.entries(session)) sessionStorage.setItem(k, v);
  const worker = { controller: controller ? new ServiceWorker() : null, addEventListener: (type, fn) => (workerListeners[type] = workerListeners[type] || []).push(fn),
    removeEventListener() {}, ready: new Promise(() => {}), getRegistrations: async () => [] };
  const location = new URL(LINK + search);
  location.reload = () => { w.reloads++; };
  const caches = {
    has: async (n) => stores.has(n), delete: async (n) => stores.delete(n), keys: async () => [...stores.keys()],
    open: async (n) => { if (!stores.has(n)) stores.set(n, new Map()); return { keys: async () => [...stores.get(n).keys()].map((url) => ({ url })),
      put: async (url, response) => { stores.get(n).set(url, response); }, match: async (url) => { const r = stores.get(n).get(url); return r ? r.clone() : undefined; }, delete: async (url) => stores.get(n).delete(url) }; },
  };
  const w = { document: doc, location, localStorage, sessionStorage, caches, navigator: { serviceWorker: worker, storage: {} }, ServiceWorker, Storage: PageStorage,
    history: { state: null, replaceState: (s, t, url) => { location.href = url; } }, console: { log() {}, warn() {} }, performance: { now: () => clock.now },
    setTimeout: (fn, ms) => clock.add(fn, ms, false), setInterval: (fn, ms) => clock.add(fn, ms, true),
    clearTimeout: (id) => clock.timers.delete(id), clearInterval: (id) => clock.timers.delete(id),
    addEventListener: (type, fn) => (listeners[type] = listeners[type] || []).push(fn), pageMeta: () => '', fetch: async () => { throw new TypeError('no host'); },
    URL, URLSearchParams, Promise, JSON, Math, Date, Object, Array, String, Number, Map, Set, reloads: 0, ...(stock || {}) };
  w.window = w;
  w.run = (name) => { const names = Object.keys(w); new Function(...names, code(name)).apply(w, names.map((n) => w[n])); };
  w.takeWorker = () => { worker.controller = new ServiceWorker(); for (const fn of workerListeners.controllerchange || []) fn({}); };
  w.fromWorker = (data) => { for (const fn of workerListeners.message || []) fn({ data }); };
  w.fire = (type, event = {}) => { for (const fn of listeners[type] || []) fn(event); };
  return Object.assign(w, { worker, clock, posted, stores, bar: () => doc.getElementById('bar').style.width, line: () => doc.getElementById('progress-text').textContent });
}

// The cover's bar is ours, however long the visitor reads the storage question before Start (a worker comes only after it)
for (const readFor of [0, 4000, 15000, 120000]) {
  let open;
  const calls = [];
  const w = page({ stock: { ueStartGate: new Promise((r) => { open = r; }), progressBar: (v) => calls.push(v), progressShow: (t) => calls.push(t) } });
  w.run('mwh-cover.js');
  await settle();
  await w.clock.run(readFor);
  const early = w.document.documentElement.classList.contains('mwh-steps');
  open('desktop');
  await settle();
  await w.clock.run(1500);
  w.takeWorker();
  await w.clock.run(3000);   // (a slow link: the worker is still reading the list)
  const asked = w.posted.filter((m) => m.type === 'mwh-startup-plan?').length;
  w.fromWorker({ type: 'mwh-startup-plan', total: 200 * 1048576, ready: 0.5 });
  w.ueBootDownload = { bytes: 10 * 1048576, total: 50 * 1048576 };
  await w.clock.run(1000);
  w.progressShow('Loading the level... 3 s', 0.4);
  check(!early && !w.document.documentElement.classList.contains('mwh-steps') && asked > 2 && /^Loading the Creator: 10 of 150 MB/.test(w.line()) && calls.length === 0,
    `cover: Start after ${readFor / 1000} s shows the bytes, not the stock bar (${w.line()}; stock calls ${calls.length}; steps ${early})`);
}
{
  // a page without our worker still gets its own cover back
  const w = page({ controller: true, stock: { ueStartGate: Promise.resolve(''), progressBar() {}, progressShow() {} } });
  w.run('mwh-cover.js');
  await settle();
  await w.clock.run(14000);
  check(w.document.documentElement.classList.contains('mwh-steps'), 'cover: without a plan the page\'s own cover comes back');
}
{
  // the start's own seconds are measured for the next visit, but not of a start that failed (its card lifts the cover)
  for (const failed of [false, true]) {
    const w = page({ controller: true, stock: { ueStartGate: Promise.resolve(''), progressBar() {}, progressShow() {}, mwhStorage: { keep: true } } });
    w.run('mwh-cover.js');
    await settle();
    w.fromWorker({ type: 'mwh-startup-progress', loaded: 100, total: 100, ready: 1 });
    await w.clock.run(20000);
    w.mwhStartFailed = failed;
    w.document.body.dataset.ready = '1';
    await w.clock.run(1000);
    check((w.localStorage.getItem('mwh-cover-tail-s') !== null) === !failed, `cover: a ${failed ? 'failed start is not' : 'start is'} measured (${w.localStorage.getItem('mwh-cover-tail-s')})`);
  }
}

const CACHE = 'ue-od-v1:/app/';
const stored = (blocks) => new Map([[CACHE, new Map(Array.from({ length: blocks }, (x, i) => [`https://game.test/app/__od/b/aa/${blocks * 65536}/65536/${i}`, 1]))]]);
const files = [{ url: 'a.ucas', size: 1, sha1: 'aa' }];
{
  // a visit that keeps nothing writes no setting of the game's or the template's to the browser, and reads its own back
  const w = page({ search: '?keep=0', stock: { ueStartGate: Promise.resolve('') } });
  w.run('mwh-storage.js');
  await w.ueStartGate;
  for (const key of ['mwh.skinDetail', 'mwh.webcam.mirror', 'ue.game.renderer']) w.localStorage.setItem(key, '1');
  check(Object.keys(w.localStorage).length === 0 && w.localStorage.getItem('mwh.skinDetail') === '1', `memory only: no setting is written (${Object.keys(w.localStorage)})`);
  w.localStorage.setItem('other', 'x');
  check(w.localStorage.other === 'x', 'memory only: another page\'s key is not touched');
}
{
  // Delete takes the settings with the data
  const w = page({ stores: stored(32), local: { 'mwh.skinDetail': '2', 'mwh.webcam.preview': '0', 'ue.game.gpucheck': 'x', 'mwh-cover-tail-s': '[20]', other: 'x' }, stock: { ueStartGate: Promise.resolve('') } });
  w.run('mwh-storage.js');
  await settle();
  const button = w.document.body.all().find((e) => e.tag === 'button' && /^Delete downloaded data/.test(e.textContent));
  check(!!button, 'delete: the question offers it when data is stored');
  if (button) await button.onclick();
  check(Object.keys(w.localStorage).join() === 'other' && !w.stores.has(CACHE), `delete: the game's settings go with the data (${Object.keys(w.localStorage)})`);
}
{
  // next to nothing stored, and the box left empty: the cache goes; an earlier visit's data stays, but the worker hears that this visit writes nothing
  for (const [blocks, search] of [[4, '?keep=0'], [32, '?keep=0']]) {
    const w = page({ search, stores: stored(blocks), controller: true, stock: { ueStartGate: Promise.resolve('') } });
    w.run('mwh-storage.js');
    await w.ueStartGate;
    const said = w.posted.filter((m) => m.type === 'mwh-visit').at(-1);
    check(w.stores.has(CACHE) === (blocks > 16) && said && said.keep === false, `memory only: ${blocks} blocks stored before (cache there: ${w.stores.has(CACHE)}; the worker heard ${JSON.stringify(said)})`);
  }
}
{
  // the worker hears the visit's choice before the page's list, and both again when it asks (it was stopped and started)
  const w = page({ search: '?keep=1', stock: { ueStartGate: Promise.resolve('') } });
  w.run('mwh-storage.js');
  await w.ueStartGate;
  w.takeWorker();
  w.navigator.serviceWorker.controller.postMessage({ type: 'bind', files });
  w.fromWorker({ type: 'mwh-who?' });
  const [first, bind, again] = w.posted;
  check(w.posted.length === 3 && first.type === 'mwh-visit' && first.keep === true && bind.type === 'bind' && again.type === 'mwh-visit' && again.files === files && again.at > 0,
    `a restarted worker's question is answered with the choice and the list (${JSON.stringify(w.posted)})`);
  w.fromWorker({ type: 'mwh-stale-build' });
  w.fromWorker({ type: 'mwh-stale-build' });
  const notes = w.document.body.all().filter((e) => e.id === 'mwh-stale');
  const button = notes[0] && notes[0].all().find((e) => e.tag === 'button');
  if (button) button.onclick();
  check(notes.length === 1 && w.reloads === 1, 'a page whose build is gone says so once, with Reload');
  const later = notes[0] && notes[0].all().find((e) => e.tag === 'button' && e.textContent === 'Later');
  if (later) later.onclick();
  w.fromWorker({ type: 'mwh-stale-build' });
  check(later && notes[0].hidden && w.document.body.all().filter((e) => e.id === 'mwh-stale').length === 1, 'the notice can be put away, and stays away');
}
{
  // the connection is gone while the Creator loads: the cover says so, and that it goes on by itself; its time left is measured anew once it is back
  const w = page({ controller: true, stock: { ueStartGate: Promise.resolve(''), progressBar() {}, progressShow() {} } });
  w.run('mwh-cover.js');
  await settle();
  const MB = 1048576;
  w.fromWorker({ type: 'mwh-startup-plan', total: 200 * MB, ready: 0.5 });
  let loaded = 0;
  const flow = async (seconds, rate) => { for (let k = 0; k < seconds * 2; k++) { loaded += rate / 2; w.fromWorker({ type: 'mwh-startup-progress', loaded: loaded * MB, total: 200 * MB, ready: 0.5 }); await w.clock.run(500); } };
  await flow(8, 5);
  const before = w.line();
  w.fromWorker({ type: 'mwh-line', down: true });
  await w.clock.run(1000);
  const gone = w.line();
  for (let k = 0; k < 10; k++) { await w.clock.run(10000); w.fromWorker({ type: 'mwh-line', down: true }); }
  await w.clock.run(1000);
  const still = w.line();
  w.fromWorker({ type: 'mwh-line', down: false });
  await w.clock.run(500);
  const back = w.line();
  await flow(4, 5);
  check(/40 of 100 MB, about/.test(before) && gone === 'The connection is gone. Loading goes on by itself once it is back' && still === gone, `cover: a line that is gone is said (${before} | ${gone} | ${still})`);
  check(back === 'Loading the Creator: 40 of 100 MB' && /^Loading the Creator: 60 of 100 MB, about \d+ s left$/.test(w.line()), `cover: and it goes on (${back} | ${w.line()})`);
  // a worker the browser stopped meanwhile says nothing more: its last word does not stand for ever
  w.fromWorker({ type: 'mwh-line', down: true });
  await w.clock.run(1000);
  const said = w.line();
  await w.clock.run(40000);
  check(said === gone && w.line() !== gone, `cover: a word the worker does not repeat is dropped (${w.line()})`);
}
{
  // the browser says it is online again: the worker hears it from the page at once
  const w = page({ controller: true, stock: { ueStartGate: Promise.resolve('') } });
  w.run('mwh-storage.js');
  await settle();
  w.fire('online');
  check(w.posted.some((m) => m.type === 'mwh-online'), `online: the worker is told (${JSON.stringify(w.posted)})`);
}
{
  // before the visitor chose, the page does not say what it keeps
  const w = page({ controller: true, stock: { ueStartGate: Promise.resolve('') } });
  w.run('mwh-storage.js');
  await settle();
  w.fromWorker({ type: 'mwh-who?' });
  check(w.posted.length === 1 && w.posted[0].keep === null, 'before the choice the worker hears no choice');
}
{
  // one lost device is forgotten, a second within ten minutes stands; other reasons stand
  const now = Date.now();
  const run = (session) => { const w = page({ session }); w.run('mwh-gpu.js'); return w.sessionStorage; };
  const lost = (at, why = 'device-lost') => JSON.stringify({ why, from: 'desktop', at });
  const once = run({ 'ue.Game.gpuFallback': lost(now), 'ue.Game.gpuRestart': 'device-lost-forward' });
  check(once.getItem('ue.Game.gpuFallback') === null && once.getItem('ue.Game.gpuRestart') === 'device-lost', 'a lost GPU: the first loss is forgotten');
  const twice = run({ 'ue.Game.gpuFallback': lost(now), 'mwh.gpuLostAt': String(now - 200000) });
  check(twice.getItem('ue.Game.gpuFallback') !== null, 'a lost GPU: a second loss soon after stands');
  const reloaded = run({ 'ue.Game.gpuFallback': lost(now), 'mwh.gpuLostAt': String(now) });
  check(reloaded.getItem('ue.Game.gpuFallback') !== null, 'a lost GPU: the record that stands is not forgotten by the next reload');
  const memory = run({ 'ue.Game.gpuFallback': lost(now, 'gpu-out-of-memory') });
  check(memory.getItem('ue.Game.gpuFallback') !== null, 'a GPU out of memory: the record stands');
}

// After an update the page opens under the old build's worker: the page asks for the newest one, tells the old one nothing meanwhile, and Start waits for the change
{
  // r: the registration; how the host answers and what the old worker does are the case's
  const visit = async ({ controller = true, session = {}, search = '', locks = [], update = async () => {}, answer = (r) => r } = {}) => {
    const w = page({ controller, session, search, stock: { ueStartGate: Promise.resolve('') } });
    const old = w.worker.controller;
    const r = { active: old, waiting: null, installing: null, updates: 0 };
    r.update = async () => { r.updates++; await update(r, w); return r; };
    w.worker.getRegistration = async () => answer(r);
    w.navigator.locks = { request: () => new Promise(() => {}), query: async () => ({ held: locks.map((name) => ({ name })) }) };
    w.run('mwh-gpu.js');
    let how = null;
    w.mwhNewestWorker.then((x) => { how = x; });
    await settle();
    return { w, r, old, how: () => how, told: () => w.posted.filter((m) => m.type === 'mwh-page-lock').length };
  };
  const takes = (v) => { v.r.active = {}; v.r.waiting = null; v.w.takeWorker(); };
  const first = await visit({ controller: false });
  check(first.how() === 'none' && first.r.updates === 0, `the newest worker: a first visit asks nothing (${first.how()}, ${first.r.updates})`);
  const same = await visit();
  check(same.how() === 'same' && same.r.updates === 1 && same.told() === 1, `the newest worker: the same build goes on at once and tells its worker (${same.how()}, ${same.told()})`);
  const next = await visit({ update: async (r) => { r.waiting = {}; } });
  await next.w.clock.run(1000);
  const quiet = next.told();
  takes(next);
  await next.w.clock.run(200);
  check(next.how() === 'new' && quiet === 0 && next.told() === 1, `the newest worker: the old one is told nothing, the new one is, once it has taken over (${next.how()}, ${quiet}, ${next.told()})`);
  const stuck = await visit({ update: async (r) => { r.waiting = {}; } });
  await stuck.w.clock.run(39000);
  const waited = stuck.how();
  await stuck.w.clock.run(3000);
  check(waited === null && stuck.how() === 'old' && stuck.told() === 1, `the newest worker: an old one that does not let go is waited for 40 s, not for ever (${waited}, ${stuck.how()})`);
  const other = await visit({ locks: ['mwh-page-other1'], update: async (r) => { r.waiting = {}; } });
  await other.w.clock.run(5000);
  check(other.how() === 'old', `the newest worker: a page open in another tab keeps the old one, so the wait is short (${other.how()})`);
  const refused = await visit({ update: async (r) => { r.installing = {}; } });
  refused.r.installing = null;
  await refused.w.clock.run(200);
  check(refused.how() === 'same', `the newest worker: one that could not be installed is not waited for (${refused.how()})`);
  const offline = await visit({ update: async () => { throw new TypeError('no host'); } });
  check(offline.how() === 'unknown' && offline.told() === 1, `the newest worker: no answer, and the visit goes on (${offline.how()})`);
  const slow = await visit({ update: () => new Promise(() => {}) });
  await slow.w.clock.run(7000);
  check(slow.how() === 'unknown', `the newest worker: a host that hangs is waited for 6 s (${slow.how()})`);
  const reloaded = await visit({ session: { 'ue.isolation.reload': '1' } });
  check(reloaded.how() === 'same' && reloaded.r.updates === 0, `the newest worker: the page's one reload does not ask again (${reloaded.how()}, ${reloaded.r.updates})`);
  // Start waits for it, and the cover says why when that takes a moment
  for (const how of ['new', 'same']) {
    let done;
    const w = page({ search: '?keep=0', controller: true, stock: { ueStartGate: Promise.resolve('desktop'), mwhNewestWorker: new Promise((resolve) => { done = resolve; }) } });
    w.run('mwh-storage.js');
    let open = false;
    w.ueStartGate.then((reason) => { open = reason; });
    await settle();
    await w.clock.run(1000);
    const early = open, line = w.line();
    done(how);
    await settle();
    check(early === false && open === 'desktop' && /new version/.test(line), `Start waits for the newest worker (${how}: ${early}, ${open}, ${line})`);
  }
}

// A slider's drag locks the pointer, and Chrome on Windows says of every raw move that no button is down: the page puts the held ones back
{
  const w = page();
  w.run('mwh-gpu.js');
  const move = (buttons) => { const e = { buttons }; w.fire('mousemove', e); return e.buttons; };
  w.fire('mousedown', { button: 0 });
  const free = move(0);
  w.document.pointerLockElement = {};
  const locked = move(0), own = move(2);
  w.fire('mousedown', { button: 2 });
  const two = move(0);
  w.fire('mouseup', { button: 0 }); w.fire('mouseup', { button: 2 });
  check(free === 0 && locked === 1 && own === 2 && two === 3 && move(0) === 0, `a locked pointer's move carries the held buttons, a free one's stays as it is (${[free, locked, own, two, move(0)]})`);
}

// "Almost ready" is said for some seconds only: a start that takes longer counts
{
  const w = page({ controller: true, stock: { ueStartGate: Promise.resolve(''), progressBar() {}, progressShow() {} } });
  w.run('mwh-cover.js');
  await settle();
  w.fromWorker({ type: 'mwh-startup-plan', total: 100 * 1048576, ready: 1 });
  w.fromWorker({ type: 'mwh-startup-progress', loaded: 100 * 1048576, total: 100 * 1048576, ready: 1 });
  await w.clock.run(7000);
  const soon = w.line();
  await w.clock.run(20000);
  const late = w.line();
  await w.clock.run(60000);
  check(/almost ready/.test(soon) && /slower than usual \(2\d s so far\)/.test(late) && /\(8\d s so far\)/.test(w.line()), `cover: past its time the line counts (${soon} | ${late} | ${w.line()})`);
}

// The RHI's one-shot buffers: destroyed once every command buffer that uses them is submitted, never before, and no other buffer
{
  const gpu = (search) => {
    class GPUBuffer { constructor(d) { this.usage = d.usage; this.dead = 0; } destroy() { this.dead++; } }
    class GPUBindGroup { constructor(d) { this.d = d; } }
    class GPUComputePassEncoder { setBindGroup() {} end() {} }
    class GPUCommandEncoder { copyBufferToBuffer() {} copyBufferToTexture() {} beginComputePass() { return new GPUComputePassEncoder(); } finish() { return {}; } }
    class GPUQueue { submit() {} }
    class GPUDevice { createBuffer(d) { return new GPUBuffer(d); } createBindGroup(d) { return new GPUBindGroup(d); } createCommandEncoder() { return new GPUCommandEncoder(); } }
    class GPUAdapter { async requestDevice() { return new GPUDevice(); } }
    const win = { addEventListener() {} };
    new Function('window', 'location', 'sessionStorage', 'GPUDevice', 'GPUBufferUsage', 'GPUCommandEncoder', 'GPUComputePassEncoder', 'GPUQueue', 'GPUAdapter', 'addEventListener', code('mwh-gpu.js'))(
      win, { search }, {}, GPUDevice, { COPY_SRC: 4, UNIFORM: 64 }, GPUCommandEncoder, GPUComputePassEncoder, GPUQueue, GPUAdapter, () => {});
    return { win, device: new GPUDevice(), queue: new GPUQueue() };
  };
  const { win, device, queue } = gpu('');
  const make = (usage, mappedAtCreation = true) => device.createBuffer({ usage, mappedAtCreation, size: 16 });
  const e1 = device.createCommandEncoder(), e2 = device.createCommandEncoder();
  const copied = make(4), twice = make(4), plain = make(4 | 8), late = make(4, false), unused = make(4), uni = make(64), idle = make(64);
  e1.copyBufferToBuffer(copied); e1.copyBufferToBuffer(twice); e2.copyBufferToBuffer(twice); e1.copyBufferToTexture({ buffer: plain }); e1.copyBufferToBuffer(late);
  const group = device.createBindGroup({ entries: [{ binding: 0, resource: { buffer: plain } }, { binding: 1, resource: { buffer: uni } }, { binding: 2, resource: {} }] });
  device.createBindGroup({ entries: [{ binding: 0, resource: { buffer: idle } }] });
  const p1 = e1.beginComputePass(), p2 = e2.beginComputePass();      // (two passes open at once)
  p1.setBindGroup(0, group); p2.setBindGroup(0, group); p2.setBindGroup(1, null);
  p1.end(); p2.end();
  const c1 = e1.finish(), c2 = e2.finish();
  check([copied, twice, uni].every((x) => x.dead === 0), 'one-shot buffers: none goes before its submit');
  queue.submit([c1]);
  check(copied.dead === 1 && twice.dead === 0 && uni.dead === 0, 'one-shot buffers: one goes with its last command buffer, not with the first');
  queue.submit([c2]);
  check(twice.dead === 1 && uni.dead === 1, 'one-shot buffers: used by two encoders, gone after both');
  check([plain, late, unused, idle].every((x) => x.dead === 0), 'one-shot buffers: other buffers and ones no command uses are left alone');
  // (a property or a hash on a WebGPU object keeps it out of the browser's small collections; a hash shows in no way here)
  check([copied, twice, uni, plain, unused, idle, group].every((x) => Object.getOwnPropertySymbols(x).length === 0), 'one-shot buffers: nothing is hung on the objects');
  check(win.mwhGpuOneShot.made === 5 && win.mwhGpuOneShot.destroyed === 3, `one-shot buffers: counted (${win.mwhGpuOneShot.made}, ${win.mwhGpuOneShot.destroyed})`);
  for (let k = 0; k < 2000; k++) { device.createCommandEncoder().beginComputePass(); const e = device.createCommandEncoder(); e.copyBufferToBuffer(make(4)); }   // (dropped by the engine, never ended or finished)
  const e3 = device.createCommandEncoder(), after = make(4); e3.copyBufferToBuffer(after); queue.submit([e3.finish()]);
  check(after.dead === 1, 'one-shot buffers: encoders that were dropped do not get in the way');
  check(gpu('?mwhgpu=0').win.mwhGpuOneShot === undefined, 'one-shot buffers: ?mwhgpu=0 leaves the engine alone');
}

// The character worked on last: kept beside the data by a visit that keeps it, offered by the next one, and gone with Delete
const CHARACTER = 'mwh-character-v1:/app/';
{
  const stores = stored(32), bytes = new Uint8Array([80, 75, 3, 4, 200, 0, 7]);
  const visit = async (search) => { const w = page({ search, stores, stock: { ueStartGate: Promise.resolve('') } }); w.run('mwh-storage.js'); await w.ueStartGate; return w; };
  const first = await visit('?keep=1');
  check(first.mwhStorage.last === null, 'character: a first visit has none to offer');
  const [one, two] = await Promise.all([first.mwhStorage.keepCharacter('Ada', true, new Uint8Array([1])), first.mwhStorage.keepCharacter('Zo\u00eb, 2*', true, bytes)]);
  check(one && two && stores.get(CHARACTER).size === 1, 'character: the last one written is the one kept');
  const next = await visit('?keep=1');
  const last = next.mwhStorage.last;
  check(last && last.name === 'Zo\u00eb, 2*' && last.unsaved === true && Buffer.from(await last.blob.arrayBuffer()).equals(Buffer.from(bytes)), 'character: the next visit has its name, its mark and its bytes');
  await next.mwhStorage.keepCharacter('Bo', false, new Uint8Array([9]), 'a1');
  check(last.mine === '' && (await visit('?keep=1')).mwhStorage.last.mine === 'a1', 'character: and which saved one it is');
  check(Buffer.from(await last.blob.arrayBuffer()).equals(Buffer.from(bytes)) && (await visit('?keep=1')).mwhStorage.last.unsaved === false, 'character: the one on offer outlives the visit\'s own first autosave');
  const memory = await visit('?keep=0');
  check(memory.mwhStorage.last === null && !(await memory.mwhStorage.keepCharacter('No', true, bytes)) && (await visit('?keep=1')).mwhStorage.last.name === 'Bo', 'character: a visit in memory only offers none and writes none');
  const asked = page({ stores, stock: { ueStartGate: Promise.resolve('') } });
  asked.run('mwh-storage.js');
  await settle();
  const texts = asked.document.body.all().map((e) => e.textContent);
  check(texts.some((x) => /the character you worked on last \(Bo\)/.test(x)), 'character: the cover says that one is kept');
  const open = await visit('?keep=1');
  await asked.document.body.all().find((e) => e.tag === 'button' && /^Delete downloaded data/.test(e.textContent)).onclick();
  check(!stores.has(CHARACTER) && !(await open.mwhStorage.keepCharacter('Late', true, bytes)) && !stores.has(CHARACTER), 'character: Delete takes it too, and a tab still open writes no other');
}

// A browser without room for a character: the game hears of it, once
{
  const stores = stored(32), bytes = new Uint8Array([80, 75]);
  const w = page({ search: '?keep=1', stores, stock: { ueStartGate: Promise.resolve('') } }), told = [];
  w.run('mwh-storage.js');
  await w.ueStartGate;
  const s = w.mwhStorage, open = w.caches.open;
  s.onRefused = (why) => told.push(why);
  check(await s.keepCharacter('Ada', true, bytes) && !told.length, 'full: a write that works tells nothing');
  w.caches.open = async () => ({ put: async () => { throw Object.assign(new Error('Quota exceeded.'), { name: 'QuotaExceededError' }); }, match: async () => 1 });
  check(!(await s.keepCharacter('Ada', true, bytes)) && !(await s.keepEntry('fa.mwh', bytes)) && told.join() === 'full', 'full: the first refused write is told, the next ones are not');
  w.caches.open = open;
  check(await s.keepEntry('fa.mwh', bytes) && s.refused === 'full', 'full: with room again the writes go on');
}

// The saved characters (My Characters): beside the data as well, read by the next visit, and gone with Delete
const LIBRARY = 'mwh-characters-v1:/app/';
{
  const stores = stored(32), text = (s) => new TextEncoder().encode(s), read = (b) => new TextDecoder().decode(b);
  const visit = async (search) => { const w = page({ search, stores, stock: { ueStartGate: Promise.resolve('') } }); w.run('mwh-storage.js'); await w.ueStartGate; return w; };
  const parts = (packed) => { const out = []; for (let at = 0; packed && at < packed.length;) { const n = new DataView(packed.buffer).getUint32(at, true); out.push(read(packed.slice(at + 4, at + 4 + n))); at += 4 + n; } return out; };
  const names = () => [...stores.get(LIBRARY).keys()].map((url) => url.split('/').pop()).sort().join();
  const save = async (w, key, file, name) => { await w.mwhStorage.keepEntry(file + '.mwh', text('PK' + name)); await w.mwhStorage.keepEntry(file + '.face.png', text('face of ' + name));
    return w.mwhStorage.keepEntry(key + '.json', text(JSON.stringify({ key, file, name }))); };
  const first = await visit('?keep=1');
  check(first.mwhStorage.library === null, 'library: a first visit has none');
  check(await save(first, 'a', 'fa', 'Ada') && await save(first, 'b', 'fb', 'Zo\u00eb') && await first.mwhStorage.keepEntry('fb.body.png', text('body')), 'library: a visit that keeps its data writes them');
  const next = await visit('?keep=1'), got = parts(next.mwhStorage.library);
  check(got.length === 6 && JSON.parse(got[0]).name === 'Ada' && got[1] === 'face of Ada' && got[2] === '' && JSON.parse(got[3]).name === 'Zo\u00eb' && got[5] === 'body', 'library: the next visit has their names and pictures');
  check(await next.mwhStorage.readEntry('fb.mwh') && read(next.mwhStorage.reads['fb.mwh']) === 'PKZo\u00eb', 'library: a file is read when it is asked for');
  check(!(await next.mwhStorage.readEntry('fx.mwh')) && next.mwhStorage.reads['fx.mwh'] === null, 'library: a file that is not there is said to be missing');
  // deleted: its line goes, its file stays for Undo until it is a day old
  await next.mwhStorage.dropEntry('a.json');
  check(parts((await visit('?keep=1')).mwhStorage.library).length === 3 && /fa\.mwh/.test(names()), 'library: a deleted one is not listed, its file is still there for Undo');
  for (const [url, r] of stores.get(LIBRARY)) if (/fa\./.test(url)) stores.get(LIBRARY).set(url, new Response(await r.clone().blob(), { headers: { 'x-mwh-at': String(Date.now() - 2 * 864e5) } }));
  await visit('?keep=1');
  check(names() === 'b.json,fb.body.png,fb.face.png,fb.mwh', 'library: a day later its file goes');
  // a line without its file (a tab closed while it was written) is no character
  const cut = text('{"key":"c","file":"fc","name":"Cut"}'), at = [...stores.get(LIBRARY).keys()][0].replace(/[^/]*$/, '');
  check(!(await next.mwhStorage.keepEntry('c.json', cut)) && !/c\.json/.test(names()), 'library: a line is not written before its file');
  stores.get(LIBRARY).set(at + 'c.json', new Response(cut));
  stores.get(LIBRARY).set(at + 'd.json', new Response(text('{"key":')));
  check(parts((await visit('?keep=1')).mwhStorage.library).length === 3 && !/c\.json|d\.json/.test(names()), 'library: a line without its file is let go');
  // saved over: a new file, the line, and the file before it goes. A device that is full takes no new file: the one before stays, with its line
  const over = async (w, file, name, before) => { const ok = await save(w, 'b', file, name); for (const tail of ['.mwh', '.face.png', '.body.png']) await w.mwhStorage.dropEntry(before + tail); return ok; };
  const full = await visit('?keep=1'), open = full.caches.open, told = [];
  full.mwhStorage.onRefused = (why) => told.push(why);
  full.caches.open = async (n) => { const c = await open(n); return { ...c, put: async (url, r) => { if (/\.mwh$/.test(url)) throw new Error('QuotaExceededError'); return c.put(url, r); } }; };
  check(!(await over(full, 'fg', 'Zo\u00eb', 'fb')) && /b\.json.*fb\.body\.png,fb\.face\.png,fb\.mwh/.test(names()) && parts((await visit('?keep=1')).mwhStorage.library).length === 3, 'library: a file that does not fit leaves the character saved before');
  await over(full, 'fi', 'Zo\u00eb', 'fg');
  check(told.join() === 'full' && full.mwhStorage.refused === 'full' && !next.mwhStorage.refused, 'library: the game is told once that the device is full');
  const tab = await visit('?keep=1');
  check(await over(next, 'fh', 'Zo\u00eb', 'fb') && !/fb\./.test(names()) && /fh\.mwh/.test(names()), 'library: saved over, the file before goes');
  check(!(await tab.mwhStorage.keepEntry('b.json', text('{"key":"b","file":"fb","name":"Zoe"}'))) && JSON.parse(parts((await visit('?keep=1')).mwhStorage.library)[0]).file === 'fh', 'library: another tab that knows the old file does not take the new one away');
  const memory = await visit('?keep=0');
  check(memory.mwhStorage.library === null && !(await save(memory, 'm', 'fm', 'No')) && !/m\.json/.test(names()) && !(await memory.mwhStorage.dropEntry('b.json')) && /b\.json/.test(names()),
    'library: a visit in memory only reads none, writes none and deletes none');
  const asked = page({ stores, stock: { ueStartGate: Promise.resolve('') } });
  asked.run('mwh-storage.js');
  await settle();
  check(asked.document.body.all().some((e) => /The character you saved in My Characters is kept with it: deleting the data deletes it too/.test(e.textContent)), 'library: the cover says what Delete takes');
  await asked.document.body.all().find((e) => e.tag === 'button' && /^Delete downloaded data/.test(e.textContent)).onclick();
  check(!stores.has(LIBRARY) && !(await save(next, 'l', 'fl', 'Late')) && !stores.has(LIBRARY), 'library: Delete takes them, and a tab still open writes no other');
}

// The page code inside MwhPage.cpp (its EM_ASM blocks), run against the same mock and a small heap
const CPP = readFileSync(path.join(HERE, '..', 'Source', 'MetaWebHuman', 'MwhPage.cpp'), 'utf8').replace(/\r\n/g, '\n');
// the block that starts at the first EM_ASM after marker, as a function of the page's window and the block's arguments
function emAsm(marker) {
  const at = Math.max(CPP.indexOf(marker), 0), open = /EM_ASM(?:_INT)?\(\{/.exec(CPP.slice(at));
  const from = at + open.index + open[0].length;
  // (it ends at the brace that stands as far in as its own line)
  const tabs = /^\t*/.exec(CPP.slice(CPP.lastIndexOf('\n', from - 1) + 1))[0];
  const to = CPP.slice(from).search(new RegExp('\\n' + tabs + '\\}(?:, [^\\n]*)?\\);\\n'));
  if (CPP.indexOf(marker) < 0 || to < 0) throw new Error('no EM_ASM block after ' + marker);
  const body = CPP.slice(from, from + to).replace(/\$(\d)/g, 'args[$1]');
  return (w, heap, ...args) => { const all = { ...w, ...heap, args, TextEncoder, Atomics, console: { log() {}, error() {} } }; const names = Object.keys(all).filter((n) => n !== 'run');
    return new Function(...names, body)(...names.map((n) => all[n])); };
}
function heapOf(bytes) { const b = new SharedArrayBuffer(bytes); return { HEAP32: new Int32Array(b), HEAPU32: new Uint32Array(b), HEAPU8: new Uint8Array(b) }; }
const readJson = (heap, at) => JSON.parse(new TextDecoder().decode(heap.HEAPU8.slice(at + 16, at + 16 + heap.HEAP32[at / 4 + 1])));
{
  // a character link pasted into the open page's address bar reaches the game
  const w = page(), heap = heapOf(65536), fired = [];
  w.window = w;
  w.addEventListener = (type, fn) => fired.push([type, fn]);
  emAsm('FMemory::Memzero(GLink')(w, heap, 1024, 16384);
  const change = (hash) => { w.location.hash = hash; for (const [type, fn] of fired) if (type === 'hashchange') fn({}); };
  change('#c=Abc_-9');
  check(heap.HEAP32[256] === 1 && readJson(heap, 1024).share === 'Abc_-9' && readJson(heap, 1024).shareProblem === '', 'a link pasted into the open page: its code is there');
  change('#top');
  check(heap.HEAP32[256] === 1, 'another fragment says nothing');
  change('#c=' + 'a'.repeat(12001));
  check(heap.HEAP32[256] === 2 && readJson(heap, 1024).shareProblem === 'long', 'a link too long is named as such');
}
{
  // the tab's title and the question before leaving, while the character has edits no file holds
  for (const [search, asks] of [['', true], ['?harness=1', false], ['?harness=1&leave=ask', true]]) {
    const w = page({ search }), on = new Set(), heap = heapOf(1024);
    w.document.title = 'The Creator';
    w.addEventListener = (type, fn) => on.add(type + ':' + (type === 'beforeunload' ? (w.leave = fn, 'x') : ''));
    w.removeEventListener = (type, fn) => { if (fn === w.leave) on.delete(type + ':x'); };
    const show = (name, unsaved, ask = unsaved) => emAsm('void ShowCharacter(')({ ...w, UTF8ToString: () => name }, heap, 0, unsaved ? 1 : 0, ask ? 1 : 0);
    show('Ada', false);
    check(w.document.title === 'Ada - The Creator' && on.size === 0, 'leaving: a preset as it comes asks nothing' + search);
    show('Ada', true); show('Bo', true);
    check(w.document.title === 'Bo* - The Creator' && on.has('beforeunload:x') === asks, `leaving: with edits the tab has its star and ${asks ? 'asks' : 'a test run asks nothing'}${search}`);
    if (asks) {
      const event = () => { const e = { prevented: 0, preventDefault() { this.prevented++; } }; w.leave(e); return e; };
      check(event().prevented === 1 && event().returnValue, 'leaving: the browser is told to ask');
      const card = w.document.createElement('div');
      card.id = 'error';
      card.style.display = 'block';
      w.document.body.append(card);
      check(event().prevented === 0, 'leaving: a game that has stopped asks nothing');
    }
    show('Celeste', false, true);
    check(w.document.title === 'Celeste - The Creator' && on.has('beforeunload:x') === asks, 'leaving: a preset over unsaved edits has no star, and leaving still asks for them' + search);
    show('Bo', false);
    check(on.size === 0 && w.document.title === 'Bo - The Creator', 'leaving: once saved it asks nothing');
  }
}
{
  // the live answer says that this browser refused a character, before the game listened or after
  for (const early of [true, false]) {
    const w = page(), heap = heapOf(65536);
    w.mwhStorage = { refused: early ? 'full' : undefined };
    emAsm('FMemory::Memzero(GInfo')({ ...w, window: w, navigator: {} }, heap, 1024, 4096);
    if (!early) { check(heap.HEAP32[256] === 0, 'full: the game hears nothing while all is well'); w.mwhStorage.onRefused('full'); }
    check(heap.HEAP32[256] === 1 && readJson(heap, 1024).store === 'full', 'full: the game hears of it' + (early ? ' as it starts' : ''));
  }
}
{
  // Ctrl+S and Ctrl+Y are the game's, every other key stays the browser's
  const w = page(), keys = [];
  w.addEventListener = (type, fn) => keys.push([type, fn]);
  emAsm("the browser's own Ctrl+S")(w, heapOf(64));
  const held = (e) => { let n = 0; for (const [type, fn] of keys) if (type === 'keydown') fn({ key: '', preventDefault() { n++; }, ...e }); return n === 1; };
  check(held({ key: 's', ctrlKey: true }) && held({ key: 'S', metaKey: true }) && held({ key: 'y', ctrlKey: true }), 'keys: the browser\'s Save page and history stay shut');
  check(held({ key: 'F9' }) && held({ key: 'H', ctrlKey: true, shiftKey: true }), 'keys: Firefox\'s reader and history stay shut');
  check(!held({ key: 's' }) && !held({ key: 'r', ctrlKey: true }) && !held({ key: 's', ctrlKey: true, shiftKey: true }) && !held({ key: 'S', ctrlKey: true, altKey: true })
    && !held({ key: 'h', ctrlKey: true }) && !held({ key: 'H', metaKey: true, shiftKey: true }), 'keys: no other key is taken');
}
{
  // the kept character goes from the page to the game, and comes back as a file that is picked
  const w = page(), heap = heapOf(65536), kept = [], offered = [];
  heap.HEAPU8.set([80, 75, 3, 4], 512);
  w.mwhStorage = { keep: true, keepCharacter: (...a) => kept.push(a), last: { name: 'Ada', unsaved: true, mine: 'a1', blob: new Blob([new Uint8Array([80, 75])]) } };
  w.mwhIO = { offer: (list, skipped) => offered.push([list, skipped]) };
  const named = { ...w, UTF8ToString: () => 'Ada' };
  check(emAsm('bool KeepCharacter(')(named, heap, 0, 1, 512, 4, 0) === 1 && kept.length === 1 && kept[0][0] === 'Ada' && kept[0][3] === 'Ada' && kept[0][1] === true && [...kept[0][2]].join() === '80,75,3,4', 'character: its bytes reach the store');
  w.mwhStorage.keep = false;
  check(emAsm('bool KeepCharacter(')(named, heap, 0, 1, 512, 4) === 0 && kept.length === 1, 'character: not in a visit that keeps nothing');
  emAsm('void OpenKeptCharacter(')(w, heap);
  check(offered.length === 1 && offered[0][0][0].name === 'character.mwh' && offered[0][0][0].file.size === 2, 'character: opened, it is offered as a picked file');
  w.pageMeta = undefined;
  emAsm("its address and its renderer pick, written into GAnswer")(w, heap, 1024, 16384);
  const answer = readJson(heap, 1024);
  check(answer.lastName === 'Ada' && answer.lastUnsaved === true && answer.lastMine === 'a1' && answer.keep === 0, 'character: the game hears of it as it starts');
}
{
  // the saved characters go from the page to the game in one piece, once; an entry goes back; a file comes when it is there
  const w = page(), heap = heapOf(65536), calls = [];
  w.mwhStorage = { keep: true, library: new Uint8Array([1, 2, 3]), reads: {}, keepEntry: (...a) => calls.push(['keep', a[0], [...a[1]].join()]), dropEntry: (k) => calls.push(['drop', k]), readEntry: (k) => calls.push(['read', k]) };
  const named = { ...w, UTF8ToString: () => 'fa.mwh' };
  check(emAsm('int32 KeptLibrarySize(')(w, heap) === 3, 'library: the game hears how large it is');
  emAsm('void CopyKeptLibrary(')(w, heap, 512);
  check([...heap.HEAPU8.slice(512, 515)].join() === '1,2,3' && w.mwhStorage.library === null && emAsm('int32 KeptLibrarySize(')(w, heap) === 0, 'library: it is handed over once');
  heap.HEAPU8.set([80, 75], 600);
  emAsm('bool KeepLibraryEntry(')(named, heap, 0, 600, 2);
  emAsm('void DropLibraryEntry(')(named, heap, 0);
  emAsm('void AskLibraryEntry(')(named, heap, 0);
  check(JSON.stringify(calls) === '[["keep","fa.mwh","80,75"],["drop","fa.mwh"],["read","fa.mwh"]]', 'library: entries are written, deleted and asked for by their keys');
  const size = emAsm('int32 AskedEntrySize(');
  check(size(named, heap, 0) === -1, 'library: a file still being read');
  w.mwhStorage.reads['fa.mwh'] = null;
  check(size(named, heap, 0) === -2, 'library: a file that is not there');
  w.mwhStorage.reads['fa.mwh'] = new Uint8Array([7, 8, 9]);
  check(size(named, heap, 0) === 3, 'library: a file that has been read');
  emAsm('void CopyAskedEntry(')(named, heap, 0, 700);
  check([...heap.HEAPU8.slice(700, 703)].join() === '7,8,9' && !('fa.mwh' in w.mwhStorage.reads), 'library: its bytes, once');
  w.mwhStorage.keep = false;
  check(emAsm('bool KeepLibraryEntry(')(named, heap, 0, 600, 2) === 0 && calls.length === 3, 'library: nothing is written in a visit that keeps nothing');
}
{
  // Reload: on a page with a link's fragment too; for the full view the record of the lost GPU goes and the address asks for it
  const w = page({ search: '?saved=memory#c=abc', session: { 'ue.Game.gpuFallback': '{}', 'ue.Game.gpuRestart': 'x', other: '1' } });
  w.window = w;
  const reload = emAsm('void Reload(bool bFullView)');
  reload(w, {}, 0);
  check(w.reloads === 1 && w.sessionStorage.getItem('ue.Game.gpuFallback') === '{}' && !/tier=/.test(w.location.href), 'reload: the page loads again, nothing else changes');
  reload(w, {}, 1);
  check(w.reloads === 2 && w.sessionStorage.getItem('ue.Game.gpuFallback') === null && w.sessionStorage.getItem('other') === '1' && /[?&]tier=desktop.*#c=abc$/.test(w.location.href), `reload for the full view: ${w.location.href}`);
}
{
  // the files of a large folder: the list the game reads is always whole, the character's own files are in it
  const w = page(), heap = heapOf(262144), picked = [];
  w.window = w;
  w.document.createElement = () => { const input = { style: {}, addEventListener: (type, fn) => { if (type === 'change') input.change = fn; }, remove() {}, click() {} }; picked.push(input); return input; };
  w.document.body.appendChild = () => {};
  emAsm('FMemory::Memzero(GFilesInfo')(w, heap, 1024, 65536);
  const offer = (names, size = 1000) => { w.mwhIO.pick(true); const input = picked.at(-1); input.files = names.map((n) => ({ name: n, webkitRelativePath: n, size })); input.change(); const got = readJson(heap, 1024); w.mwhIO.release(); return got; };
  const small = offer(['p/b.json', 'p/a.dna', 'p/readme.txt']);
  check(small.files.map((f) => f.name).join() === 'p/b.json,p/a.dna' && small.skipped.txt === 1 && !small.skipped.toomany, 'a small folder: every file, in its own order');
  const meshes = offer(['p/head.glb', 'p/a.obj', 'p/readme.txt']);
  check(meshes.files.map((f) => f.name).join() === 'p/head.glb,p/a.obj', 'mesh files alone: all of them');
  const both = offer(['p/scan1.obj', 'p/scan2.glb', 'p/a.dna', 'p/b.json'], 400 * 1024 * 1024);
  check(both.files.map((f) => f.name).join() === 'p/a.dna,p/b.json' && !Object.keys(both.skipped).some((k) => k.startsWith('toomuch')), 'meshes beside a .dna: not read, and they take none of its room');
  const many = Array.from({ length: 5000 }, (x, i) => `Project/Saved/Some/Deep/Folder/settings_\u00e9_${i}.json`);
  many.splice(4000, 0, 'Project/Export/Ada/Ada.json', 'Project/Export/Ada/Ada.dna', 'Project/Export/Ada.mwh', 'Project/x.zip');
  for (let i = 0; i < 3000; i++) many.push(`Project/odd.ext${i}`);
  const big = offer(many);
  const names = big.files.map((f) => f.name);
  check(names.slice(0, 4).join() === 'Project/Export/Ada.mwh,Project/Export/Ada/Ada.dna,Project/Export/Ada/Ada.json,Project/x.zip' && names.length > 500 && names.length + big.skipped.toomany === 5004,
    `a large folder: the character's files first, the rest counted (${names.length} listed, ${big.skipped.toomany} left)`);
  check(big.skipped.other > 2900 && Object.keys(big.skipped).length < 40, `a large folder: its odd extensions are counted together (${Object.keys(big.skipped).length} kinds)`);
}

console.log(`${failures ? 'FAILED' : 'OK'}: ${passes} checks passed, ${failures} failed`);
process.exit(failures ? 1 : 0);
