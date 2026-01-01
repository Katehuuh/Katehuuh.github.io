// The visitor's storage choice (Docs/CYCLE2.md, "Content"). Nothing of this page is stored in the visitor's browser before they choose.
//
// By default a visit keeps everything it downloads in memory: the data worker (sw.js) holds the blocks in its own memory, writes no
// Cache Storage, OPFS or IndexedDB entry and asks the network with cache 'no-store', so the browser's HTTP cache keeps nothing either; the
// worker's registration goes away when the page does (the one exception is a host that cannot send the isolation headers, where the same
// worker is the isolation worker and stays). Before the load starts the cover shows one check box, off: "Keep downloaded data on this
// browser (about X GB)". Ticked, the visit stores what it downloads in the data cache (Cache Storage) and the next visit starts from it.
// On a later visit that has data stored, the check box is replaced by "Delete downloaded data (X GB)", which stops the worker's writes,
// deletes the cache and says so.
//
// The choice is the data cache's existence (this script creates it when the visitor ticks the box and deletes it on Delete; the worker
// looks with caches.has, sw_ondemand.js "Storage"). The script is loaded after wasm-gate.js and puts the choice into window.ueStartGate,
// the promise the page's loader waits for before it registers the worker or fetches anything.
//   ?keep=1 or ?keep=0   no question: keep or do not keep (tests and links); a harness run (?harness=1) asks nothing and keeps nothing
//   ?storage=ask         ask even in a harness run
(function () {
  'use strict';
  const gate = window.ueStartGate;
  if (!gate || typeof gate.then !== 'function') return;
  const q = new URLSearchParams(location.search);
  const scopePath = new URL('./', new URL('sw.js', location.href)).pathname;   // the data worker's scope (the page's folder)
  const CACHE = 'ue-od-v1:' + scopePath;                                       // sw_ondemand.js: the data cache of this scope
  const STOCK = ['ue-data-v1', 'ue-data-v2:' + scopePath];                     // the stock worker's, if this site ever ran it
  const CHOICE = 'mwh.storage.choice';                                         // sessionStorage: this visit's choice, over the page's one reload
  const TAIL_KEY = 'mwh-cover-tail-s';                                         // mwh-cover.js: the start's own seconds, kept only when keeping
  const state = window.mwhStorage = { keep: false, bytes: 0, deletedBytes: 0 };
  // the loader's one reload of this visit (isolation fallback or ?sw=0), read now, before the loader clears its mark: the gate reports
  // 'not-ios' instead of the reload on desktop browsers, so its reason alone would ask the question a second time
  const RELOAD_MARK = (() => {
    try { return sessionStorage.getItem('ue.isolation.reload') === '1' || sessionStorage.getItem('ue.sw.unregistered') === '1'; } catch (e) { return false; }
  })();
  const GB = 1e9;
  const gb = (n) => { const v = n / GB; return v >= 10 ? String(Math.round(v)) : v >= 0.1 ? v.toFixed(1) : '0.1'; };

  // what the data cache holds: the bytes of its blocks, from the keys alone (the worker's block key ends <size>/<block size>/<index>, a
  // sliver's <first>-<last>), so no entry is read
  async function storedBytes() {
    let total = 0;
    try {
      if (!(await caches.has(CACHE))) return 0;
      const cache = await caches.open(CACHE);
      for (const request of await cache.keys()) {
        const p = request.url.split('/__od/')[1];
        if (!p) continue;
        const f = p.split('/');
        if (f[0] === 'b' && f.length === 5) {
          const size = Number(f[2]), bs = Number(f[3]), i = Number(f[4]);
          if (size > 0 && bs > 0 && i >= 0) total += Math.max(0, Math.min(bs, size - i * bs));
        } else if (f[0] === 's' && f.length === 4) {
          const [a, b] = f[3].split('-').map(Number);
          if (b >= a) total += b - a + 1;
        }
      }
    } catch (e) { /* no Cache Storage here: nothing is stored */ }
    return total;
  }

  // what a visit that keeps its data will hold: the module and the start-up set (what the first view reads), and every file of the build
  async function plan() {
    try {
      const r = await fetch('ondemand.json', { cache: 'no-store' });
      const m = await r.json();
      const block = m.block || 1048576;
      const files = m.files || {};
      const blockSize = (f, i) => Math.max(0, Math.min(f.bs || block, f.size - i * (f.bs || block)));
      let start = 0, all = 0;
      for (const [path, f] of Object.entries(files)) {
        all += f.size || 0;
        if (/\.wasm$/.test(path)) start += f.size || 0;
      }
      for (const s of Array.isArray(m.startup) ? m.startup : []) {
        const f = files[s[0]];
        if (f) for (let i = s[1]; i <= s[2]; i++) start += blockSize(f, i);
      }
      return { start, all };
    } catch (e) { return { start: 0.45 * GB, all: 0 }; }
  }

  async function dropCaches() {
    for (const name of await caches.keys()) if (name === CACHE || STOCK.includes(name)) await caches.delete(name);
  }

  // Delete: the worker stops writing first (it answers), then the cache goes
  async function deleteData() {
    const c = navigator.serviceWorker && navigator.serviceWorker.controller;
    if (c) {
      await new Promise((resolve) => {
        const id = Math.random();
        const on = (e) => { if (e.data && e.data.type === 'mwh-keep' && e.data.id === id) { navigator.serviceWorker.removeEventListener('message', on); resolve(); } };
        navigator.serviceWorker.addEventListener('message', on);
        c.postMessage({ type: 'mwh-keep', on: false, id });
        setTimeout(resolve, 3000);
      });
    }
    await dropCaches();
    // everything else a visit that kept its data left: the page template's and the cover's localStorage keys, the engine's Saved
    // folders in OPFS (its config, its log), and (when the page goes) the worker's registration
    try {
      for (const key of Object.keys(localStorage)) if (/^ue\./.test(key) || key === TAIL_KEY) localStorage.removeItem(key);
    } catch (e) { /* none */ }
    try { sessionStorage.removeItem(CHOICE); } catch (e) { /* none */ }
    try {
      const root = await navigator.storage.getDirectory();
      for (const name of ['config', 'settings', 'logs']) await root.removeEntry(name, { recursive: true }).catch(() => {});
    } catch (e) { /* no OPFS here */ }
    try {
      if ('serviceWorker' in navigator) {
        const registrations = (await navigator.serviceWorker.getRegistrations()).filter((r) => new URL(r.scope).pathname === scopePath);
        addEventListener('pagehide', (e) => { if (!e.persisted) for (const r of registrations) { try { r.unregister(); } catch (x) { /* none */ } } });
      }
    } catch (e) { /* none */ }
  }

  // What a visit that keeps nothing still does by itself, and how it is stopped:
  //  - the engine's own Saved folder (its config, its log) lives in OPFS unless the address says ?saved=memory (WasmStartup.cpp), which it
  //    does from here on (the engine reads the address when it starts, after this gate)
  //  - the page template's own localStorage keys (ue.<project>.gpucheck, .renderer ...) are held in memory for the visit
  //  - the worker's registration is removed when the page goes (the reference is taken now: a promise started in pagehide does not finish);
  //    a host that needs the isolation worker keeps it, which is that worker
  function keepNothing() {
    try {
      const u = new URL(location.href);
      if (!u.searchParams.has('saved')) { u.searchParams.set('saved', 'memory'); history.replaceState(history.state, '', u.toString()); }
    } catch (e) { /* the engine keeps its Saved folder where it does */ }
    try {
      const held = new Map();
      const proto = Storage.prototype;
      const set = proto.setItem, get = proto.getItem, remove = proto.removeItem;
      const ours = (storage, key) => storage === localStorage && /^ue\./.test(String(key));
      proto.setItem = function (key, value) { if (ours(this, key)) { held.set(String(key), String(value)); return; } return set.call(this, key, value); };
      proto.getItem = function (key) { return ours(this, key) && held.has(String(key)) ? held.get(String(key)) : get.call(this, key); };
      proto.removeItem = function (key) { if (ours(this, key)) { held.delete(String(key)); return; } return remove.call(this, key); };
    } catch (e) { /* the template's keys stay where they are */ }
    if (pageMeta('ue-sw-isolation') !== '1' && 'serviceWorker' in navigator) {
      navigator.serviceWorker.ready.then((registration) => {
        addEventListener('pagehide', (e) => { if (!e.persisted) { try { registration.unregister(); } catch (x) { /* none */ } } });
      }, () => {});
    }
  }

  // The visit's mode takes effect: ticked, the data cache is made (the worker keeps from the moment it sees it); not, none exists
  async function apply(keep) {
    state.keep = keep;
    try { sessionStorage.setItem(CHOICE, keep ? 'keep' : 'memory'); } catch (e) { /* private window */ }
    try {
      if (keep) {
        await caches.open(CACHE);
        if (navigator.storage && navigator.storage.persist) navigator.storage.persist().catch(() => {});
      } else if (await caches.has(CACHE) && (await storedBytes()) === 0) {
        await caches.delete(CACHE);   // (an earlier "keep" that never stored anything)
      }
    } catch (e) { console.log('PAGE STORAGE ' + e); }
    if (!keep) keepNothing();
    console.log('PAGE STORAGE ' + (keep ? 'keep' : 'memory only') + ' (stored before: ' + state.bytes + ' bytes)');
  }

  const STYLE = '#mwh-storage{margin:14px auto 0;max-width:460px;text-align:left;color:var(--text,#ddd);font:14px/1.45 system-ui,sans-serif}' +
    '#mwh-storage label{display:flex;gap:10px;align-items:flex-start;cursor:pointer;font-weight:600}' +
    '#mwh-storage input[type=checkbox]{width:18px;height:18px;margin:2px 0 0;flex:none;accent-color:var(--accent,#f0b429)}' +
    '#mwh-storage p{margin:8px 0 0;color:var(--muted,#999);font-size:13px}' +
    '#mwh-storage .row{display:flex;gap:10px;margin-top:14px;flex-wrap:wrap}' +
    '#mwh-storage button{font:inherit;padding:8px 18px;border-radius:6px;border:1px solid var(--line,#444);background:#2a2d31;color:var(--text,#ddd);cursor:pointer}' +
    '#mwh-storage button.primary{background:var(--accent,#f0b429);border-color:var(--accent,#f0b429);color:#111;font-weight:600}' +
    '#mwh-storage button:disabled{opacity:.55;cursor:default}' +
    '#mwh-storage .done{color:var(--done,#8cc152)}';

  function ask() {
    return new Promise(async (resolve, reject) => {
     try {
      const loader = document.getElementById('loader');
      const host = loader && loader.parentNode ? loader.parentNode : document.getElementById('cover');
      const style = document.createElement('style');
      style.id = 'mwh-storage-style';
      style.textContent = STYLE;
      document.head.appendChild(style);
      const box = document.createElement('div');
      box.id = 'mwh-storage';
      box.setAttribute('role', 'group');
      box.setAttribute('aria-label', 'Storage');
      if (loader) loader.hidden = true;
      host.appendChild(box);
      const [have, sizes] = await Promise.all([storedBytes(), plan()]);
      state.bytes = have;
      const el = (tag, text, cls) => { const e = document.createElement(tag); if (text) e.textContent = text; if (cls) e.className = cls; return e; };
      let keep = null;
      const render = (note) => {
        box.textContent = '';
        let start;
        if (have > 1e6 && state.deletedBytes === 0) {
          // data is stored: the check box is replaced by the Delete button
          box.append(el('label', 'This browser keeps ' + gb(have) + ' GB of downloaded data, so this start is fast.'));
          box.append(el('p', 'It stays on this device until you delete it.'));
          const row = el('div', '', 'row');
          const del = el('button', 'Delete downloaded data (' + gb(have) + ' GB)');
          del.type = 'button';
          del.onclick = async () => {
            del.disabled = true;
            del.textContent = 'Deleting...';
            await deleteData();
            const left = await storedBytes();
            state.deletedBytes = have - left;
            state.bytes = left;
            if (left > 1e6) { render('Not everything could be deleted: ' + gb(left) + ' GB is left. Close other tabs of this page and try again.'); return; }
            render('Deleted ' + gb(have) + ' GB of downloaded data. Nothing from this page is kept on this browser now.');
          };
          start = el('button', 'Start', 'primary');
          row.append(del, start);
          box.append(row);
        } else {
          const label = el('label');
          const input = el('input');
          input.type = 'checkbox';
          input.id = 'mwh-keep';
          input.checked = !!keep;
          input.onchange = () => { keep = input.checked; };
          label.append(input, el('span', 'Keep downloaded data on this browser (about ' + gb(sizes.start) + ' GB)'));
          box.append(label);
          box.append(el('p', 'Off: everything stays in memory, nothing is written to this browser, and the next visit downloads it again. On: ' +
            'it stays on this device until you delete it here, and the next visit starts much faster. It grows with what you pick (presets, hair, ' +
            'skin textures)' + (sizes.all ? ', up to about ' + gb(sizes.all) + ' GB if you try everything.' : '.')));
          start = el('button', 'Start', 'primary');
          const row = el('div', '', 'row');
          row.append(start);
          box.append(row);
        }
        if (note) box.append(el('p', note, 'done'));
        start.onclick = async () => {
          start.disabled = true;
          const wasKept = have > 1e6 && state.deletedBytes === 0;
          await apply(wasKept ? true : !!keep);
          box.remove();
          style.remove();
          if (loader) loader.hidden = false;
          resolve();
        };
        start.focus();
      };
      render('');
     } catch (e) { reject(e); }
    });
  }

  window.ueStartGate = gate.then(async (reason) => {
    try {
      const reloaded = reason === 'isolation-reload' || reason === 'sw-reload' || RELOAD_MARK;
      let saved = null;
      try { saved = sessionStorage.getItem(CHOICE); } catch (e) { /* none */ }
      if (reloaded && saved) { await apply(saved === 'keep'); return reason; }   // (the same visit: the page's one reload; its choice applies again, keepNothing included)
      if (q.has('keep')) { await apply(q.get('keep') === '1'); return reason; }
      if (reason === 'harness' && q.get('storage') !== 'ask') { await apply(false); return reason; }
      await ask();
    } catch (e) {
      // (the question could not be shown: the visit goes on in memory only, and says so)
      console.log('PAGE STORAGE the question failed (' + e + '): memory only');
      state.keep = false;
      for (const id of ['mwh-storage', 'mwh-storage-style']) { const n = document.getElementById(id); if (n) n.remove(); }
      const loader = document.getElementById('loader');
      if (loader) loader.hidden = false;
    }
    return reason;
  });
})();
