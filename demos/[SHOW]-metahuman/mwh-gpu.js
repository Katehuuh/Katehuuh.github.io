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
// Guard: the first validation error about a destroyed buffer turns the script off for the page's life (one warning).
// Off with ?mwhgpu=0 in the page's address (the engine's own behaviour, for comparisons).
(() => {
  if (typeof GPUDevice === 'undefined' || typeof GPUBufferUsage === 'undefined' || typeof GPUCommandEncoder === 'undefined') return;
  if (new URLSearchParams(location.search).get('mwhgpu') === '0') return;
  const SRC = GPUBufferUsage.COPY_SRC, UNI = GPUBufferUsage.UNIFORM;
  const S = window.mwhGpuOneShot = { made: 0, destroyed: 0, on: true };
  const pending = new WeakMap();    // one-shot buffer -> its uses recorded and not yet submitted
  const encoderUses = new WeakMap(); // command encoder -> the one-shot buffers its commands use (once per use)
  const bufferUses = new WeakMap();  // command buffer -> the same, from its encoder
  const groups = new WeakMap();      // bind group -> the one-shot uniform buffers in it
  const passEncoder = new WeakMap(); // compute pass -> its command encoder

  const use = (encoder, buffer) => {
    const n = pending.get(buffer);
    if (n === undefined) return;
    pending.set(buffer, n + 1);
    let list = encoderUses.get(encoder);
    if (!list) encoderUses.set(encoder, list = []);
    list.push(buffer);
  };
  const wrap = (proto, name, make) => { const f = proto[name]; if (typeof f === 'function') proto[name] = make(f); };

  wrap(GPUDevice.prototype, 'createBuffer', (f) => function (d) {
    const b = f.apply(this, arguments);
    if (S.on && d && d.mappedAtCreation && (d.usage === SRC || d.usage === UNI)) { pending.set(b, 0); S.made++; }
    return b;
  });
  wrap(GPUDevice.prototype, 'createBindGroup', (f) => function (d) {
    const g = f.apply(this, arguments);
    let list = null;
    for (const e of (d && d.entries) || []) {
      const r = e.resource, b = r && (r.buffer || r);
      if (b && pending.has(b)) (list || (list = [])).push(b);
    }
    if (list) groups.set(g, list);
    return g;
  });
  wrap(GPUCommandEncoder.prototype, 'copyBufferToBuffer', (f) => function (src) { use(this, src); return f.apply(this, arguments); });
  wrap(GPUCommandEncoder.prototype, 'copyBufferToTexture', (f) => function (src) { if (src) use(this, src.buffer); return f.apply(this, arguments); });
  wrap(GPUCommandEncoder.prototype, 'beginComputePass', (f) => function () { const p = f.apply(this, arguments); passEncoder.set(p, this); return p; });
  if (typeof GPUComputePassEncoder !== 'undefined') {
    wrap(GPUComputePassEncoder.prototype, 'setBindGroup', (f) => function (index, group) {
      const list = group && groups.get(group);
      if (list) { const encoder = passEncoder.get(this); if (encoder) for (const b of list) use(encoder, b); }
      return f.apply(this, arguments);
    });
  }
  wrap(GPUCommandEncoder.prototype, 'finish', (f) => function () {
    const cb = f.apply(this, arguments);
    const list = encoderUses.get(this);
    if (list) { encoderUses.delete(this); bufferUses.set(cb, list); }
    return cb;
  });
  wrap(GPUQueue.prototype, 'submit', (f) => function (cbs) {
    const r = f.apply(this, arguments);
    for (const cb of cbs || []) {
      const list = bufferUses.get(cb);
      if (!list) continue;
      bufferUses.delete(cb);
      for (const b of list) {
        const n = pending.get(b) - 1;
        if (n > 0) { pending.set(b, n); continue; }
        pending.delete(b);
        if (S.on) { b.destroy(); S.destroyed++; }
      }
    }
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

// ... and no renderer memory (Docs/CYCLE5.md, Performance 2). The cached page still holds its whole renderer: the Wasm memory, 5 GB at 4K, once
// more for each visit made in the tab. Chrome evicts a cached page that holds a Web Lock another context asks for, and the page's service
// worker outlives the page. So the page holds a lock of its own for its whole life and tells the worker its name, now and every 20 s (which
// also keeps the worker running); the worker asks for that lock once a second (Web/sw_ondemand.js, 'mwh-page-lock'). While the page lives the
// request waits and is withdrawn; once the page is in the cache the request evicts it, and its memory is back within seconds (Back then loads
// the page, as it did before). ?mwhrelease=0 leaves this out too.
(() => {
  if (!navigator.locks || !navigator.serviceWorker || new URLSearchParams(location.search).get('mwhrelease') === '0') return;
  const name = 'mwh-page-' + Date.now().toString(36) + Math.random().toString(36).slice(2);
  navigator.locks.request(name, () => new Promise(() => {})).catch(() => {});
  const tell = () => {
    const worker = navigator.serviceWorker.controller;
    if (worker) { try { worker.postMessage({ type: 'mwh-page-lock', name }); } catch (x) { /* the worker is being replaced: the next telling reaches the new one */ } }
  };
  navigator.serviceWorker.addEventListener('controllerchange', tell);
  document.addEventListener('visibilitychange', () => { if (document.visibilityState === 'visible') tell(); });
  setInterval(tell, 20000);
  tell();
})();
