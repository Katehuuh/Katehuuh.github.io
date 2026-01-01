// The WebGPU RHI's one-shot buffers, destroyed as soon as the GPU is done with them (Docs/CYCLE3.md, GPU memory).
//
// The engine's WebGPU RHI makes small buffers mapped at creation for a single use and releases each right after recording that use
// ("the encoder keeps it until the copy ran", WebGPUTypedBuffers.cpp): the copy sources of its in-order buffer writes and fills
// (usage COPY_SRC alone, about 40 a frame, a few hundred bytes each) and the parameter buffers of its typed-buffer passes (usage
// UNIFORM alone). The release only drops the handle; the browser frees the buffer when garbage collection finds the object, and
// until then each one holds its own GPU allocation (on Direct3D 12 at least 64 KiB, the placement granularity). Between two
// collections tens of thousands of them piled up while the view moved, and the browser kept the memory they had taken: the GPU
// process grew by 2.4 GB in a zoom and orbit at a 4K canvas with nothing else alive.
//
// This script destroys such a buffer once every command buffer that uses it has been submitted, which WebGPU allows: work already
// submitted keeps it until it ran. A buffer counts as one-shot only when it was mapped at creation and its usage is exactly
// COPY_SRC or exactly UNIFORM: neither can be written again (no COPY_DST, no MAP_WRITE), so the engine can only have made it for the
// copies or bind groups it records next. Its uses are the encoder's copies from it (COPY_SRC) and the compute passes that set a
// bind group holding it (UNIFORM); a buffer with no use seen is left to the garbage collector, as before.
// What it knows of them it keeps in short lists of what is open now, looked through from the newest, and in nothing else (cycle 8). The browser's small
// collections take a WebGPU object only when nobody hung a property on it and it is no key of a Map, a Set or a WeakMap (each gives it a hash): such an
// object waits for a full collection, one every 4 to 7 s, which dropped a frame, and WeakMaps alone cost each of those 3 to 6 ms.
// Guard: the first validation error about a destroyed buffer turns the script off for the page's life (one warning).
// Off with ?mwhgpu=0 in the page's address (the engine's own behaviour, for comparisons).
(() => {
  if (typeof GPUDevice === 'undefined' || typeof GPUBufferUsage === 'undefined' || typeof GPUCommandEncoder === 'undefined') return;
  if (new URLSearchParams(location.search).get('mwhgpu') === '0') return;
  const SRC = GPUBufferUsage.COPY_SRC, UNI = GPUBufferUsage.UNIFORM;
  const S = window.mwhGpuOneShot = { made: 0, destroyed: 0, on: true };
  const MOST = 1024;                 // an entry this many entries old was dropped by the engine: it goes (its buffer is left to the collector)
  // key and value side by side
  const list = () => {
    const keys = [], values = [];
    const find = (k) => { for (let i = keys.length - 1; i >= 0; i--) if (keys[i] === k) return i; return -1; };
    return {
      size: () => keys.length,
      get(k) { const i = find(k); return i < 0 ? undefined : values[i]; },
      set(k, v) { if (keys.length >= MOST) { keys.shift(); values.shift(); } keys.push(k); values.push(v); },
      take(k) { const i = find(k); if (i < 0) return undefined; const v = values[i]; keys.splice(i, 1); values.splice(i, 1); return v; },
      each(f) { for (const v of values) f(v); },
      // drops the entries whose value a test names
      drop(test) { let n = 0; for (let i = 0; i < keys.length; i++) if (!test(values[i])) { keys[n] = keys[i]; values[n++] = values[i]; } keys.length = values.length = n; },
    };
  };
  // one-shot buffers from their creation until they are destroyed -> {buffer, uses: the uses recorded and not yet submitted, gone, at: when it was made}
  const sources = list(), uniforms = list();
  const groups = list();             // bind group with one-shot uniform buffers in it, until they are destroyed -> their entries of the list above
  const encoderUses = list();        // command encoder with uses, until it is finished -> the one-shot buffers its commands use (once per use)
  const bufferUses = list();         // command buffer, until it is submitted -> the same, from its encoder
  const passEncoder = list();        // compute pass, until it ends -> its command encoder

  const use = (encoder, entry) => {
    entry.uses++;
    let uses = encoderUses.get(encoder);
    if (!uses) encoderUses.set(encoder, uses = []);
    uses.push(entry);
  };
  const wrap = (proto, name, make) => { const f = proto[name]; if (typeof f === 'function') proto[name] = make(f); };

  wrap(GPUDevice.prototype, 'createBuffer', (f) => function (d) {
    const buffer = f.call(this, d);
    if (S.on && d && d.mappedAtCreation && (d.usage === SRC || d.usage === UNI)) { (d.usage === SRC ? sources : uniforms).set(buffer, { buffer, uses: 0, gone: false, at: performance.now() }); S.made++; }
    return buffer;
  });
  wrap(GPUDevice.prototype, 'createBindGroup', (f) => function (d) {
    const g = f.call(this, d);
    if (uniforms.size() && d && d.entries) {
      let held = null;
      for (const e of d.entries) {
        const r = e.resource, entry = r && (r.buffer ? uniforms.get(r.buffer) : uniforms.get(r));
        if (entry) (held || (held = [])).push(entry);
      }
      if (held) groups.set(g, held);
    }
    return g;
  });
  wrap(GPUCommandEncoder.prototype, 'copyBufferToBuffer', (f) => function (src) { const e = sources.get(src); if (e) use(this, e); return f.apply(this, arguments); });
  wrap(GPUCommandEncoder.prototype, 'copyBufferToTexture', (f) => function (src) { const e = src && sources.get(src.buffer); if (e) use(this, e); return f.apply(this, arguments); });
  wrap(GPUCommandEncoder.prototype, 'beginComputePass', (f) => function (d) { const p = f.call(this, d); passEncoder.set(p, this); return p; });
  if (typeof GPUComputePassEncoder !== 'undefined') {
    wrap(GPUComputePassEncoder.prototype, 'setBindGroup', (f) => function (index, group) {
      const held = groups.size() && group ? groups.get(group) : undefined;
      if (held) { const encoder = passEncoder.get(this); if (encoder) for (const e of held) use(encoder, e); }
      // (most calls carry no offsets: no arguments object for them)
      return arguments.length === 2 ? f.call(this, index, group) : f.apply(this, arguments);
    });
    wrap(GPUComputePassEncoder.prototype, 'end', (f) => function () { passEncoder.take(this); return f.call(this); });
  }
  wrap(GPUCommandEncoder.prototype, 'finish', (f) => function (d) {
    const cb = f.call(this, d);
    const uses = encoderUses.take(this);
    if (uses) bufferUses.set(cb, uses);
    return cb;
  });
  // (a buffer no use was seen of, one in a render pass's group say, is left to the collector after a moment: the lists stay short)
  const FORGET_MS = 250, SWEEP_MS = 100;
  let swept = 0;
  const sweep = () => {
    const now = performance.now();
    if (now - swept < SWEEP_MS) return 0;
    swept = now;
    let n = 0;
    const old = (entry) => { if (entry.uses === 0 && now - entry.at > FORGET_MS) { entry.gone = true; n++; } };
    sources.each(old); uniforms.each(old);
    return n;
  };
  const isGone = (entry) => entry.gone;
  const anyGone = (held) => held.some(isGone);
  wrap(GPUQueue.prototype, 'submit', (f) => function (cbs) {
    const r = f.apply(this, arguments);
    let done = 0;
    for (const cb of cbs || []) {
      const uses = bufferUses.take(cb);
      if (!uses) continue;
      for (const e of uses) {
        if (--e.uses > 0 || e.gone) continue;
        e.gone = true;
        done++;
        if (S.on) { e.buffer.destroy(); S.destroyed++; }
      }
    }
    if (sweep() + done) { sources.drop(isGone); uniforms.drop(isGone); groups.drop(anyGone); }
    return r;
  });
  wrap(GPUAdapter.prototype, 'requestDevice', (f) => function () {
    return f.apply(this, arguments).then((device) => {
      device.addEventListener('uncapturederror', (ev) => {
        if (S.on && /destroyed/i.test((ev.error && ev.error.message) || '')) {
          S.on = false;
          console.warn('mwh-gpu: a destroyed buffer was used; one-shot buffers are left to the garbage collector from now on: ' + ev.error.message);
        }
      });
      return device;
    });
  });
})();

// One lost GPU device (a driver that was reset, a computer that slept) is no reason to stay on the simplified view. The page template keeps a
// record of the loss for as long as the tab lives and starts the forward renderer from then on, whatever the address or the game's "Try the
// full view anyway" asks for (wasm-play.js recordGpuFallback, wasm-compat.js pickTier). So the first loss is forgotten as the page loads
// again: the full view starts once more; a second one within ten minutes stands (this card cannot hold it), as does a card that ran out of
// memory or could not build a pipeline. This script runs before the template's that read the record
(() => {
  const LOST_AT = 'mwh.gpuLostAt', AGAIN_MS = 600000;
  try {
    for (const key of Object.keys(sessionStorage)) {
      if (!/^ue\..*\.gpuFallback$/.test(key)) continue;
      const fell = JSON.parse(sessionStorage.getItem(key) || 'null');
      if (!fell || fell.why !== 'device-lost') continue;
      const last = Number(sessionStorage.getItem(LOST_AT)) || 0;
      sessionStorage.setItem(LOST_AT, String(fell.at));
      if (fell.at - last < AGAIN_MS) continue;
      sessionStorage.removeItem(key);
      // (what the page says of it after the cover: restarted, not "on the forward renderer")
      const restart = key.replace(/gpuFallback$/, 'gpuRestart');
      if (sessionStorage.getItem(restart) === 'device-lost-forward') sessionStorage.setItem(restart, 'device-lost');
      console.log('PAGE GPU_FALLBACK forgotten: one lost device');
    }
  } catch (e) { /* no session storage: no record either */ }
})();

// A page that is left leaves no GPU memory behind (Docs/CYCLE5.md, Performance). When a tab goes to another page Chrome keeps the page it leaves in its
// back/forward cache, frozen, for up to ten minutes: its WebGPU device with every buffer and texture stays allocated (3.7 to 6.7 GB at 4K), once more for
// each visit made in the same tab, and a visitor's card can run out. The page is told as it goes (pagehide with persisted set), so it destroys its
// devices then, which frees their memory at once; and if Chrome brings the page back (pageshow with persisted set) its device is gone, so it loads
// again, as it did (measured: Back booted the page afresh in the runs without this). ?mwhrelease=0 in the page's address leaves it out.
(() => {
  if (typeof GPUAdapter === 'undefined' || new URLSearchParams(location.search).get('mwhrelease') === '0') return;
  const devices = [];
  let released = false;
  const request = GPUAdapter.prototype.requestDevice;
  if (typeof request !== 'function') return;
  GPUAdapter.prototype.requestDevice = function () {
    return request.apply(this, arguments).then((device) => {
      devices.push(device);
      if (device.lost) device.lost.then(() => { const i = devices.indexOf(device); if (i >= 0) devices.splice(i, 1); }, () => {});
      return device;
    });
  };
  addEventListener('pagehide', (e) => {
    if (!e.persisted) return;
    for (const device of devices.splice(0)) { try { device.destroy(); released = true; } catch (x) { /* gone already */ } }
  });
  // (only a page whose device was destroyed has to load again: a restore that had nothing taken from it goes on)
  addEventListener('pageshow', (e) => { if (e.persisted && released) location.reload(); });
})();

// The buttons of a held pointer. A slider's drag locks the pointer and asks for its raw movement (index.html, unadjustedMovement); Chrome on Windows
// reads that movement without the mouse's buttons, so every move of the drag says that none is down. The game's page code takes such a move for a button
// that was let go in another window (MwhPage.cpp, the missing mouseup) and ended each drag at its first step: the slider opened its text box and
// its number stood still (seen on Windows). So while the pointer is locked a move says which buttons the presses and releases left down.
// (This script is loaded first, so it hears a move before the game's code does)
(() => {
  const BIT = [1, 4, 2, 8, 16];   // MouseEvent.button -> its bit in MouseEvent.buttons
  let down = 0;
  addEventListener('mousedown', (e) => { down |= BIT[e.button] || 0; }, true);
  addEventListener('mouseup', (e) => { down &= ~(BIT[e.button] || 0); }, true);
  addEventListener('mousemove', (e) => {
    if (down && !e.buttons && document.pointerLockElement) Object.defineProperty(e, 'buttons', { value: down, configurable: true });
  }, true);
})();

// ... and no renderer memory (Docs/CYCLE5.md, Performance 2). The cached page still holds its whole renderer: the Wasm memory, 5 GB at 4K, once
// more for each visit made in the tab. Chrome evicts a cached page that holds a Web Lock another context asks for, and the page's service
// worker outlives the page. So the page holds a lock of its own for its whole life and tells the worker its name, now and every 20 s (which
// also keeps the worker running, with its downloads and a memory-only visit's data); the worker asks for that lock once a second
// (Web/sw_ondemand.js, 'mwh-page-lock'). While the page lives the request waits and is withdrawn; once the page is in the cache the request
// evicts it, and its memory is back within seconds (Back then loads the page, as it did before). ?mwhrelease=0 leaves the lock out too (the
// page then only says that it lives).
//
// The worker of the build before. A host that cannot send the isolation headers (GitHub Pages) keeps the worker of the last visit, so after an
// update the page opens under the old build's. The browser looks for a new one only once the old one has stopped, and lets it take over only once
// the old one has nothing to do (or after 5 minutes), and the telling above kept the old one at work for as long as the page lived: a
// whole visit ran under it. Release 1's knew nothing of release 2's start packs and fetched the engine's small files one after another: 157 s to the
// character in place of 22. So the page asks for the newest worker itself as it loads, tells an old one nothing meanwhile, and Start waits for the
// change (Web/mwh-storage.js). mwhNewestWorker ends with 'none' (no worker yet: the loader registers the newest), 'same' (it was the newest), 'new'
// (the newest has taken over), 'old' (it has not, in the time it gets: a page of the old build is open in another tab and keeps its worker) or
// 'unknown' (the host did not answer: the visit goes on under the worker there is)
(() => {
  const sw = navigator.serviceWorker;
  if (!sw) return;
  const ASK_MS = 6000;           // for the host's answer
  const TAKE_MS = 40000;         // for the change: what an earlier page left the old worker to do ends within 30 s
  const OTHER_TAB_MS = 4000;     // ... and this long when another page is open, which goes on telling it
  const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));
  const query = new URLSearchParams(location.search);
  const locked = !!navigator.locks && query.get('mwhrelease') !== '0';
  const name = 'mwh-page-' + Date.now().toString(36) + Math.random().toString(36).slice(2);
  async function othersOpen() {
    try { return (await navigator.locks.query()).held.some((l) => /^mwh-page-/.test(l.name) && l.name !== name); } catch (e) { return false; }
  }
  window.mwhNewestWorker = (async () => {
    const old = sw.controller;
    if (!old || query.get('sw') === '0') return 'none';
    try {
      const r = await sw.getRegistration();
      if (!r) return 'none';
      const coming = () => !!(r.installing || r.waiting || (r.active && r.active !== old));
      // (the page's one reload under the worker it has just registered: that one is the newest)
      let reloaded = false;
      try { reloaded = sessionStorage.getItem('ue.isolation.reload') === '1'; } catch (e) { /* no session storage */ }
      if (!coming() && !reloaded) {
        const answered = await Promise.race([r.update().then(() => true), sleep(ASK_MS)]);
        if (!answered && !coming()) return 'unknown';
      }
      const since = performance.now();
      while (sw.controller === old) {
        if (!coming()) return 'same';   // (also when the new one could not be installed)
        const waited = performance.now() - since;
        if (waited > TAKE_MS || (waited > OTHER_TAB_MS && await othersOpen())) return 'old';
        await sleep(50);
      }
      return 'new';
    } catch (e) { return 'unknown'; }
  })();
  if (locked) navigator.locks.request(name, () => new Promise(() => {})).catch(() => {});
  const message = locked ? { type: 'mwh-page-lock', name } : { type: 'mwh-alive' };
  const tell = () => {
    const worker = sw.controller;
    if (worker) { try { worker.postMessage(message); } catch (x) { /* the worker is being replaced: the next telling reaches the new one */ } }
  };
  window.mwhNewestWorker.then(() => {
    sw.addEventListener('controllerchange', tell);
    document.addEventListener('visibilitychange', () => { if (document.visibilityState === 'visible') tell(); });
    setInterval(tell, 20000);
    tell();
  });
  // A page that loses its worker in mid-visit (the site's data cleared while it is open) would ask the host itself for everything it still needs, and the host has none of it (404: the
  // webcam's script). So the worker it had is registered again; it takes the page as it starts
  let had = '', asking = false;
  setInterval(async () => {
    if (sw.controller) { had = sw.controller.scriptURL; return; }
    if (!had || asking || query.get('sw') === '0') return;
    asking = true;
    try {
      const r = await sw.register(had);
      if (r.active) r.active.postMessage({ type: 'claim' });
      console.log('PAGE WORKER lost, registered again');
    } catch (e) { /* the next look tries again */ }
    asking = false;
  }, 2000);
})();
