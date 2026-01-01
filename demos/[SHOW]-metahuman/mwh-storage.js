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
// A visit that keeps its data also keeps the character worked on last (its .mwh file, some seconds after each edit), in a cache of its own, so a
// reload, a closed tab or a crash does not lose it; the next visit offers it. A visit in memory only writes none, and Delete deletes it too.
// The same goes for the characters the visitor saved (My Characters, My Presets): a cache of their own, which the next visit starts with.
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
  const LEAST = 1e6;                                                           // less than this in the data cache counts as nothing stored
  const OURS = /^(ue|mwh)\./;                                                  // localStorage: the page template's keys and the game's settings
  const CHARACTER = 'mwh-character-v1:' + scopePath;                           // the cache of the character worked on last, one entry:
  const CHARACTER_URL = new URL('__mwh/character.mwh', new URL('./', location.href)).href;
  // the saved characters' cache. An entry each: <key>.json is a character's line (its name, the key of its file ...), <file>.mwh its file, and
  // <file>.face.png and <file>.body.png its pictures (the keys have no dot)
  const LIBRARY = 'mwh-characters-v1:' + scopePath;
  const LIBRARY_BASE = new URL('__mwh/characters/', new URL('./', location.href)).href;
  const DAY = 864e5;
  const state = window.mwhStorage = { keep: false, bytes: 0, deletedBytes: 0, last: null, library: null, reads: {} };
  // the loader's one reload of this visit (isolation fallback or ?sw=0), read now, before the loader clears its mark: the gate reports
  // 'not-ios' instead of the reload on desktop browsers, so its reason alone would ask the question a second time
  const RELOAD_MARK = (() => {
    try { return sessionStorage.getItem('ue.isolation.reload') === '1' || sessionStorage.getItem('ue.sw.unregistered') === '1'; } catch (e) { return false; }
  })();
  const GB = 1e9;
  const gb = (n) => { const v = n / GB; return v >= 10 ? String(Math.round(v)) : v >= 0.1 ? v.toFixed(1) : '0.1'; };

  // What the data worker has to know of this page: whether this visit keeps its data, and the list of files the page read as it loaded (the
  // build it runs). It hears both as it takes the page, and again when it asks: a worker the browser stopped and started again has forgotten
  // them (sw_ondemand.js, askPages). The list is the loader's own, as it posts it ('bind')
  let chosen = false, list = null, listAt = 0;
  const sw = navigator.serviceWorker;
  function tell() {
    if (sw && sw.controller) sw.controller.postMessage({ type: 'mwh-visit', keep: chosen ? state.keep : null, files: list, at: listAt });
  }
  if (sw && window.ServiceWorker) {
    const post = ServiceWorker.prototype.postMessage;
    ServiceWorker.prototype.postMessage = function (message) {
      if (message && message.type === 'bind' && Array.isArray(message.files)) { list = message.files; listAt = Date.now(); }
      return post.apply(this, arguments);
    };
    sw.addEventListener('controllerchange', tell);
    // (what waits for the connection is asked for at once, not after the worker's next pause: sw_ondemand.js, "The line")
    addEventListener('online', () => { if (sw.controller) sw.controller.postMessage({ type: 'mwh-online' }); });
    sw.addEventListener('message', (event) => {
      const type = event.data && event.data.type;
      if (type === 'mwh-who?') tell();
      else if (type === 'mwh-stale-build') sayStale();
    });
  }
  // A new build was published while this page was open and the files of its own are not known any more: whatever it still has to load fails.
  // The page says so once, above everything, until the visitor reloads or puts it away (it lies over the panels an export needs)
  function sayStale() {
    say('mwh-stale', 'A newer version of the Creator is online, and this page cannot load anything new. Export your character to keep it, then reload. ',
      [['Reload', () => location.reload()], ['Later', (note) => { note.hidden = true; }]]);
  }
  function say(id, words, buttons) {
    if (document.getElementById(id)) return;
    const note = document.createElement('div');
    note.id = id;
    note.setAttribute('role', 'alert');
    note.style.cssText = 'position:fixed;left:50%;top:16px;transform:translateX(-50%);z-index:2147483647;max-width:min(92vw,560px);padding:12px 16px;' +
      'border-radius:6px;background:#1c1c1c;color:#f2f2f2;font:14px/1.45 system-ui,sans-serif;box-shadow:0 2px 12px rgba(0,0,0,.5)';
    const text = document.createElement('span');
    text.textContent = words;
    const button = ([label, act]) => {
      const b = document.createElement('button');
      b.type = 'button';
      b.textContent = label;
      b.style.cssText = 'font:inherit;margin-left:6px;padding:4px 14px;border-radius:5px;border:1px solid #555;background:#2a2d31;color:#f2f2f2;cursor:pointer';
      b.onclick = () => act(note);
      return b;
    };
    note.append(text, ...buttons.map(button));
    (document.body || document.documentElement).appendChild(note);
  }

  // The character worked on last: {name, unsaved (it had edits no file holds), mine (its key in My Characters), blob (its .mwh file)}, or null. Read whole as the visit starts,
  // so the visit's own first autosave does not take it away before the visitor has answered the offer
  async function readCharacter() {
    try {
      if (!(await caches.has(CHARACTER))) return null;
      const kept = await (await caches.open(CHARACTER)).match(CHARACTER_URL);
      if (!kept) return null;
      const bytes = await kept.arrayBuffer();
      return { name: decodeURIComponent(kept.headers.get('x-mwh-name') || '') || 'MetaHuman', unsaved: kept.headers.get('x-mwh-unsaved') === '1', mine: kept.headers.get('x-mwh-mine') || '', blob: new Blob([bytes]) };
    } catch (e) { return null; }
  }
  // A write this browser refused (no room left, most often): the first one of a visit goes to the game, which says it on screen (MwhPage.cpp's live
  // answer sets onRefused; refused keeps it for a game that listens later)
  function tellRefused(what, e) {
    console.log('PAGE STORAGE ' + what + ' could not be kept: ' + e);
    if (state.refused) return;
    state.refused = /quota/i.test(`${e && e.name} ${e}`) ? 'full' : 'refused';
    if (state.onRefused) state.onRefused(state.refused);
  }
  // The game's autosave (MwhPage::KeepCharacter), one after the other. Not once the visitor has deleted the data in another tab: the data
  // cache's existence is the choice
  let writing = Promise.resolve(false);
  state.keepCharacter = (name, unsaved, bytes, mine) => {
    writing = writing.then(async () => {
      try {
        if (!state.keep || !(await caches.has(CACHE))) return false;
        const headers = { 'content-type': 'application/octet-stream', 'x-mwh-name': encodeURIComponent(name), 'x-mwh-unsaved': unsaved ? '1' : '0', 'x-mwh-mine': mine || '' };
        await (await caches.open(CHARACTER)).put(CHARACTER_URL, new Response(new Blob([bytes]), { headers }));
        return true;
      } catch (e) { tellRefused('the character', e); return false; }
    });
    return writing;
  };

  // The saved characters, for the game (MwhPage::TakeKeptLibrary): one array of bytes, for each character its line, its face picture and its body
  // picture, each after its length (4 bytes, little-endian; 0: none). The files stay here until one is asked for (readEntry): 3 MB each. A line
  // whose file is not here is let go, and so is a file no line names any more, once it is a day old: until then a deleted character can come back
  // (Undo) in the tab that deleted it
  const entryUrl = (key) => LIBRARY_BASE + encodeURIComponent(key);
  async function libraryKeys() {
    if (!(await caches.has(LIBRARY))) return [];
    return (await (await caches.open(LIBRARY)).keys()).map((r) => decodeURIComponent(r.url.slice(LIBRARY_BASE.length)));
  }
  async function countSaved() {
    try { return (await libraryKeys()).filter((key) => key.endsWith('.json')).length; } catch (e) { return 0; }
  }
  async function readLibrary() {
    try {
      const keys = await libraryKeys();
      if (!keys.length) return null;
      const cache = await caches.open(LIBRARY), named = new Set(), parts = [];
      const bytesOf = async (key) => (keys.includes(key) ? new Uint8Array(await (await cache.match(entryUrl(key))).arrayBuffer()) : new Uint8Array(0));
      for (const key of keys) {
        if (!key.endsWith('.json')) continue;
        const line = await bytesOf(key);
        const file = fileOf(line);
        if (!file || !keys.includes(file + '.mwh')) { await cache.delete(entryUrl(key)); continue; }
        named.add(file);
        parts.push(line, await bytesOf(file + '.face.png'), await bytesOf(file + '.body.png'));
      }
      for (const key of keys) {
        if (key.endsWith('.json') || named.has(key.split('.')[0])) continue;
        const at = Number((await cache.match(entryUrl(key))).headers.get('x-mwh-at'));
        if (!(Date.now() - at < DAY)) await cache.delete(entryUrl(key));
      }
      if (!parts.length) return null;
      const packed = new Uint8Array(parts.reduce((n, p) => n + 4 + p.length, 0)), view = new DataView(packed.buffer);
      let at = 0;
      for (const p of parts) { view.setUint32(at, p.length, true); packed.set(p, at + 4); at += 4 + p.length; }
      return packed;
    } catch (e) { console.log('PAGE STORAGE the saved characters could not be read: ' + e); return null; }
  }
  // One entry written, deleted or read, in the order they were asked for (with the autosave's); reads[key]: its bytes, or null when it is not there.
  // A line is written only beside the file it names, and a file goes only when no line names it: a file that did not fit on this device, or one that
  // another tab has replaced, leaves the character saved before as it is
  const fileOf = (line) => { try { return JSON.parse(new TextDecoder().decode(line)).file || ''; } catch (e) { return ''; } };
  async function isNamed(cache, file) {
    for (const key of await libraryKeys()) {
      const line = key.endsWith('.json') && await cache.match(entryUrl(key));
      if (line && fileOf(new Uint8Array(await line.arrayBuffer())) === file) return true;
    }
    return false;
  }
  state.keepEntry = (key, bytes) => {
    writing = writing.then(async () => {
      try {
        if (!state.keep || !(await caches.has(CACHE))) return false;
        const headers = { 'content-type': 'application/octet-stream', 'x-mwh-at': String(Date.now()) }, cache = await caches.open(LIBRARY);
        if (key.endsWith('.json') && !(await cache.match(entryUrl(fileOf(bytes) + '.mwh')))) return false;
        await cache.put(entryUrl(key), new Response(new Blob([bytes]), { headers }));
        return true;
      } catch (e) { tellRefused('a saved character', e); return false; }
    });
    return writing;
  };
  state.dropEntry = (key) => {
    writing = writing.then(async () => {
      try {
        if (!state.keep || !(await caches.has(LIBRARY))) return false;
        const cache = await caches.open(LIBRARY);
        return !(!key.endsWith('.json') && await isNamed(cache, key.split('.')[0])) && await cache.delete(entryUrl(key));
      } catch (e) { return false; }
    });
    return writing;
  };
  state.readEntry = (key) => {
    delete state.reads[key];
    writing = writing.then(async () => {
      let found = null;
      try {
        const kept = (await caches.has(LIBRARY)) && await (await caches.open(LIBRARY)).match(entryUrl(key));
        if (kept) found = new Uint8Array(await kept.arrayBuffer());
      } catch (e) { /* not there */ }
      state.reads[key] = found;
      return !!found;
    });
    return writing;
  };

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
        if (/\.wasm$/.test(path) && !/\/MwhWebcam\//.test(path)) start += f.size || 0;   // (the webcam's modules come only when it is turned on)
      }
      for (const s of Array.isArray(m.startup) ? m.startup : []) {
        const f = files[s[0]];
        if (f) for (let i = s[1]; i <= s[2]; i++) start += blockSize(f, i);
      }
      return { start, all };
    } catch (e) { return { start: 0.45 * GB, all: 0 }; }
  }

  async function dropCaches() {
    for (const name of await caches.keys()) if (name === CACHE || name === CHARACTER || name === LIBRARY || STOCK.includes(name)) await caches.delete(name);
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
    // everything else a visit that kept its data left: the page template's, the game's and the cover's localStorage keys, the engine's Saved
    // folders in OPFS (its config, its log), and (when the page goes) the worker's registration
    try {
      for (const key of Object.keys(localStorage)) if (OURS.test(key) || key === TAIL_KEY) localStorage.removeItem(key);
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
  //  - the page template's own localStorage keys (ue.<project>.gpucheck, .renderer ...) and the game's settings (mwh.*: skin textures, the
  //    webcam's switches; MwhPage::StoreInt) are held in memory for the visit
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
      const ours = (storage, key) => storage === localStorage && OURS.test(String(key));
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

  // The visit's mode takes effect: ticked, the data cache is made (the worker keeps from the moment it sees it); not, a cache that holds next
  // to nothing goes, and beside one that holds an earlier visit's data (?keep=0) the worker is told that this visit writes nothing
  async function apply(keep) {
    state.keep = keep;
    try { sessionStorage.setItem(CHOICE, keep ? 'keep' : 'memory'); } catch (e) { /* private window */ }
    try {
      if (keep) {
        await caches.open(CACHE);
        if (navigator.storage && navigator.storage.persist) navigator.storage.persist().catch(() => {});
        state.last = await readCharacter();
        state.library = await readLibrary();
      } else if (await caches.has(CACHE) && (await storedBytes()) <= LEAST) {
        await caches.delete(CACHE);   // (an earlier "keep" that stored nothing worth keeping: the question calls it nothing too)
        await caches.delete(CHARACTER);
        await caches.delete(LIBRARY);
      }
    } catch (e) { console.log('PAGE STORAGE ' + e); }
    chosen = true;
    tell();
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
      const [have, sizes, last, saved] = await Promise.all([storedBytes(), plan(), readCharacter(), countSaved()]);
      state.bytes = have;
      const el = (tag, text, cls) => { const e = document.createElement(tag); if (text) e.textContent = text; if (cls) e.className = cls; return e; };
      let keep = null;
      const render = (note) => {
        box.textContent = '';
        let start;
        if (have > LEAST && state.deletedBytes === 0) {
          // data is stored: the check box is replaced by the Delete button
          box.append(el('label', 'This browser keeps ' + gb(have) + ' GB of downloaded data, so this start is fast.'));
          box.append(el('p', last ? 'It stays on this device until you delete it, and so does the character you worked on last (' + last.name + ').'
            : 'It stays on this device until you delete it.'));
          if (saved) box.append(el('p', (saved === 1 ? 'The character you saved in My Characters is' : 'The ' + saved + ' characters you saved in My Characters are') +
            ' kept with it: deleting the data deletes ' + (saved === 1 ? 'it' : 'them') + ' too.'));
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
            if (left > LEAST) { render('Not everything could be deleted: ' + gb(left) + ' GB is left. Close other tabs of this page and try again.'); return; }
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
          box.append(el('p', 'Off: everything stays in memory, none of it is written to this browser, and the next visit downloads it again. On: ' +
            'it stays on this device until you delete it here, the characters you work on and save are kept with it, and the next visit starts much ' +
            'faster. It grows with what you pick (presets, hair, skin textures)' + (sizes.all ? ', up to about ' + gb(sizes.all) + ' GB if you try everything.' : '.')));
          start = el('button', 'Start', 'primary');
          const row = el('div', '', 'row');
          row.append(start);
          box.append(row);
        }
        if (note) box.append(el('p', note, 'done'));
        start.onclick = async () => {
          start.disabled = true;
          const wasKept = have > LEAST && state.deletedBytes === 0;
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

  // The start runs under the newest worker (Web/mwh-gpu.js, mwhNewestWorker). It is asked for as the page loads, so the change is mostly over before
  // the visitor has pressed Start; when it is not, the cover says what the start waits for
  async function newestWorker() {
    const asked = window.mwhNewestWorker;
    if (!asked) return;
    const from = performance.now();
    const line = setTimeout(() => {
      const el = document.getElementById('progress-text');
      if (el) el.textContent = 'Updating to the new version...';
    }, 300);
    const how = await asked;
    clearTimeout(line);
    if (how !== 'none' && how !== 'same') console.log('PAGE WORKER ' + how + ' (Start waited ' + Math.round(performance.now() - from) + ' ms)');
  }

  window.ueStartGate = gate.then(async (reason) => {
    await question(reason);
    await newestWorker();
    return reason;
  });

  async function question(reason) {
    try {
      const reloaded = reason === 'isolation-reload' || reason === 'sw-reload' || RELOAD_MARK;
      let saved = null;
      try { saved = sessionStorage.getItem(CHOICE); } catch (e) { /* none */ }
      if (reloaded && saved) { await apply(saved === 'keep'); return; }   // (the same visit: the page's one reload; its choice applies again, keepNothing included)
      if (q.has('keep')) { await apply(q.get('keep') === '1'); return; }
      if (reason === 'harness' && q.get('storage') !== 'ask') { await apply(false); return; }
      await ask();
    } catch (e) {
      // (the question could not be shown: the visit goes on in memory only, and says so)
      console.log('PAGE STORAGE the question failed (' + e + '): memory only');
      state.keep = false;
      chosen = true;
      tell();
      for (const id of ['mwh-storage', 'mwh-storage-style']) { const n = document.getElementById(id); if (n) n.remove(); }
      const loader = document.getElementById('loader');
      if (loader) loader.hidden = false;
    }
  }
})();
