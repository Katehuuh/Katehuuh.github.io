// The cover's progress bar, honest (UX rounds, Docs/UX_ROUND.md: F, F2, round 3).
//
// The stock cover eases its bar towards 99 % with a fixed time constant from the moment the engine starts, whatever is still to
// download: on a cold visit it read "full" from about 15 s while the cover lifted at 40-70 s. The data worker knows what a start
// needs: the start-up set's bytes, and how many of them a start had read by the time the engine was ready when the list was recorded
// (ondemand.json "startup_ready"). The page asks it for that plan ('mwh-startup-plan?') as soon as it can, and the worker reports its
// progress while the set loads ('mwh-startup-progress').
//
// The bar runs to the Creator's first view (the published page keeps the cover up until the game's UE_RUN GAME_READY line:
// <meta name="ue-ready" content="game">), as one time line in two parts:
//  1. the bytes: the module's download first (the page's own count, ueBootDownload), then the start-up set;
//  2. the start after the bytes (the engine's last steps, then the first character's skin and hair), which takes seconds of its own: this
//     browser's last visits measured it (kept in the page's storage), 8 s until then. Since cycle 8 the first view is the start's character
//     without the models (mwh.Start.Early), which load behind her; before, this part was 33 s: the face model, then the body.
// Each part's share of the bar is its share of the expected time (the bytes' at the link's measured rate), so the bar moves at an
// even pace and neither part jumps or crawls; the seconds left count both. The line says the megabytes and, once the link has been
// watched long enough to trust (3 s of bytes flowing, a tenth of the bytes, two estimates in a row within 30 %), the seconds left:
// the first seconds of a visit are slow (the module compiles, the worker starts) and a rate taken over them is far too low.
// The bar never goes back and is never full before the cover lifts. Until the plan arrives nothing moves (the stock bar and its step
// list stay hidden: the list's figures are the module's alone and its lines are the developers'); without a plan some seconds after the
// visitor pressed Start and the worker took the page (a build without our worker) the page's own bar, line and list come back as they were.

// A file dropped on the page before the Creator has started (the cover is up for up to a minute on a slow link): the browser would open it
// or save it and the page, with the Creator still loading, would be lost. From the page's load the window takes a drop of files itself and
// says the Creator is not ready; once the Creator's own handlers are in (it creates window.mwhIO first: MwhPage.cpp, InstallFilesPage) they
// take over, and a drop it is not yet ready for gets its own message.
// The Creator takes no gamepad input, but the engine's input layer asks the browser for its pads every frame (navigator.getGamepads: about
// 5 % of the page thread's busy time in the performance audit's idle profile). The page answers "no pads" itself, at no cost
(function () {
  'use strict';
  try {
    if (typeof navigator.getGamepads === 'function') {
      const none = Object.freeze([]);
      Object.defineProperty(navigator, 'getGamepads', { value: () => none, configurable: true });
    }
  } catch (e) { /* the browser's own stays */ }
})();

(function () {
  'use strict';
  const hasFiles = (e) => {
    const types = e.dataTransfer && e.dataTransfer.types;
    return !!types && Array.prototype.indexOf.call(types, 'Files') >= 0;
  };
  let note = null;
  let hideTimer = 0;
  function say() {
    if (!note) {
      note = document.createElement('div');
      note.setAttribute('role', 'status');
      note.style.cssText = 'position:fixed;left:50%;top:16px;transform:translateX(-50%);z-index:2147483647;max-width:min(92vw,520px);padding:10px 16px;' +
        'border-radius:6px;background:#1c1c1c;color:#f2f2f2;font:14px/1.4 system-ui,sans-serif;box-shadow:0 2px 12px rgba(0,0,0,.5);text-align:center';
      note.textContent = 'The Creator is still starting up. Drop the files again once it has loaded.';
      (document.body || document.documentElement).appendChild(note);
    }
    note.style.display = 'block';
    clearTimeout(hideTimer);
    hideTimer = setTimeout(() => { note.style.display = 'none'; }, 5000);
  }
  window.addEventListener('dragover', (e) => {
    if (!window.mwhIO && hasFiles(e)) {
      e.preventDefault();
      e.dataTransfer.dropEffect = 'copy';
    }
  });
  window.addEventListener('drop', (e) => {
    if (!window.mwhIO && hasFiles(e)) {
      e.preventDefault();
      say();
    }
  });
})();

(function () {
  'use strict';
  if (!('serviceWorker' in navigator) || typeof window.progressBar !== 'function' || typeof window.progressShow !== 'function') return;
  const stockBar = window.progressBar;
  const stockShow = window.progressShow;
  const state = { plan: null, loaded: 0, samples: [], flowAt: 0, flowDone: 0, engineAt: 0, bytesDoneAt: 0, tailFrom: null, estimates: [], shownLeft: null };
  const FALLBACK_MS = 12000;         // no plan this long after a worker took the page (it reads the build's list first): the page's own cover
  const NO_WORKER_MS = 17000;        // ... or no worker this long after Start (the page's loader waits up to 15 s for one)
  const MIN_FLOW_MS = 3000;          // the rate is trusted after this long with bytes flowing ...
  const MIN_FLOW_BYTES = 5 * 1048576;   // ... and this many bytes in ...
  const MIN_FLOW_SHARE = 0.1;        // ... and this share of the bytes needed
  const AGREE = 0.30;                // two estimates in a row within this share of each other
  const TAIL_KEY = 'mwh-cover-tail-s';
  const TAIL_DEFAULT_S = 8;          // the start after the engine is ready, until this browser has measured it
  const LATE_S = 6;                  // this long after that the line stops saying "almost ready" and counts
  const BYTES_SHARE_DEFAULT = 0.65;  // the bytes' share of the bar until the link's rate is known
  let fallback = false;
  let shown = 0;
  let bytesShare = BYTES_SHARE_DEFAULT;

  // the start after the bytes, as this browser's last visits measured it (the median of up to three)
  function tailSeconds() {
    try {
      const v = JSON.parse(localStorage.getItem(TAIL_KEY) || '[]').filter((x) => typeof x === 'number' && x > 1 && x < 300);
      if (v.length) return v.slice().sort((a, b) => a - b)[Math.floor(v.length / 2)];
    } catch (e) { /* storage blocked: the default */ }
    return TAIL_DEFAULT_S;
  }
  function recordTail(seconds) {
    // (a visit that keeps nothing writes nothing: the storage choice, Web/mwh-storage.js)
    if (!(window.mwhStorage && window.mwhStorage.keep)) return;
    try {
      const v = JSON.parse(localStorage.getItem(TAIL_KEY) || '[]').filter((x) => typeof x === 'number');
      v.push(Math.round(seconds * 10) / 10);
      localStorage.setItem(TAIL_KEY, JSON.stringify(v.slice(-3)));
    } catch (e) { /* storage blocked: nothing kept */ }
  }
  const TAIL_S = tailSeconds();

  const mb = (bytes) => Math.max(0, Math.round(bytes / 1048576));
  const ready = () => !!document.body && !!document.body.dataset.ready;
  const boot = () => window.ueBootDownload || null;
  function bytes() {
    // [done, needed]: the module's download (when the page counts it), then the start-up set up to where the engine is ready
    const b = boot();
    const mod = b && b.total ? b.total : 0;
    const modDone = b && b.total ? Math.min(b.bytes || 0, mod) : 0;
    const set = state.plan ? state.plan.total * state.plan.ready : 0;
    return [modDone + Math.min(state.loaded, set), mod + set];
  }
  const active = () => !!state.plan && state.plan.total > 0 && !ready();
  function rate() {
    // bytes per second over the last ~6 s of flowing bytes; null until the link has been watched long enough to trust
    const s = state.samples;
    if (!state.flowAt || s.length < 2) return null;
    const a = s[0], z = s[s.length - 1];
    const need = bytes()[1];
    if (z.t - state.flowAt < MIN_FLOW_MS || z.done - state.flowDone < Math.max(MIN_FLOW_BYTES, MIN_FLOW_SHARE * need) || z.t - a.t < 1000) return null;
    return (z.done - a.done) / ((z.t - a.t) / 1000);
  }
  // seconds left: the bytes at the rate, then the start after them; null while not trusted
  function secondsLeft(now) {
    const [done, need] = bytes();
    if (state.bytesDoneAt) return Math.max(0, TAIL_S - (now - state.bytesDoneAt) / 1000);
    const r = rate();
    if (r === null || r < 20000) return null;
    return (need - done) / r + TAIL_S;
  }
  function stableLeft(now) {
    // shown only once two estimates a second apart agree within 30 %; then it counts down, and moves to a new estimate only
    // when that one stays more than 30 % away (so the line does not swing with the link)
    const est = secondsLeft(now);
    if (est === null) return null;
    const e = state.estimates;
    if (!e.length || now - e[e.length - 1].t >= 1000) e.push({ t: now, v: est });
    while (e.length > 3) e.shift();
    if (state.shownLeft === null) {
      if (e.length < 2) return null;
      const [p, q] = [e[e.length - 2].v, e[e.length - 1].v];
      if (Math.abs(p - q) > AGREE * Math.max(p, q)) return null;
      state.shownLeft = { t: now, v: q };
    }
    const counted = state.shownLeft.v - (now - state.shownLeft.t) / 1000;
    if (Math.abs(est - counted) > AGREE * Math.max(est, counted, 5)) state.shownLeft = { t: now, v: est };
    return Math.max(0, state.shownLeft.v - (now - state.shownLeft.t) / 1000);
  }
  // (past the time a start takes it says so and counts, and never "almost ready" for minutes: a line that stands still looks like a page that hangs)
  function leftText(s, now) {
    const over = state.bytesDoneAt ? (now - state.bytesDoneAt) / 1000 : 0;
    if (over > TAIL_S + LATE_S) return `, slower than usual (${Math.round(over)} s so far)`;
    if (s === null) return '';
    if (s < 4) return ', almost ready';
    return `, about ${s < 90 ? Math.ceil(s) + ' s' : Math.round(s / 60) + ' min'} left`;
  }
  // the worker's word that the connection is gone; it says so again with every try, so one it does not repeat (the browser stopped it) is old
  const LINE_WORD_MS = 30000;
  let lineAt = -1;
  const lineGone = (now) => lineAt >= 0 && now - lineAt < LINE_WORD_MS;
  function text(now) {
    if (lineGone(now)) return 'The connection is gone. Loading goes on by itself once it is back';
    const [done, need] = bytes();
    const left = leftText(stableLeft(now), now);
    if (state.engineAt) return `Getting the first character ready${left}`;
    if (state.bytesDoneAt) return `Starting the Creator${left}`;
    return `Loading the Creator: ${mb(done)} of ${mb(need)} MB${left}`;
  }
  function paint(fraction) {
    shown = Math.max(shown, Math.min(0.99, fraction));
    const bar = document.getElementById('bar');
    if (bar) bar.style.width = (shown * 100).toFixed(1) + '%';
    const pb = document.getElementById('progressbar');
    if (pb && pb.setAttribute) pb.setAttribute('aria-valuenow', String(Math.round(shown * 100)));
  }
  function fraction(now) {
    // one time line: the bytes' part (their share of the expected time once the rate is known), then the start's part by its seconds
    const [done, need] = bytes();
    const r = rate();
    if (r !== null && r > 20000 && !state.bytesDoneAt) {
      const bytesSeconds = need / r;
      bytesShare = Math.min(0.9, Math.max(0.35, bytesSeconds / (bytesSeconds + TAIL_S)));
    }
    const f = need > 0 ? Math.min(1, done / need) : 0;
    let v = f * bytesShare;
    if (state.bytesDoneAt) {
      // the start after the bytes: even up to 90 % of its expected seconds, then easing (it never fills before the cover lifts);
      // from where the bar was when it began (the engine can be ready before the bytes the plan expected: no jump)
      const x = (now - state.bytesDoneAt) / 1000 / TAIL_S;
      const g = x < 0.9 ? x : 0.9 + 0.1 * (1 - Math.exp(-(x - 0.9) / 0.4));
      const from = state.tailFrom === null ? bytesShare : state.tailFrom;
      v = from + (0.99 - from) * g;
    }
    return Math.min(0.99, v);
  }
  function hideSteps() {
    const steps = document.getElementById('steps');
    if (steps && !steps.hidden) steps.hidden = true;
  }
  function refresh() {
    if (!active()) return;
    hideSteps();
    const now = performance.now();
    const [done, need] = bytes();
    if (!state.flowAt && done > 0) { state.flowAt = now; state.flowDone = done; }
    if (state.flowAt) {
      state.samples.push({ t: now, done });
      while (state.samples.length > 2 && now - state.samples[0].t > 6000) state.samples.shift();
    }
    if (!state.bytesDoneAt && need > 0 && done >= need) { state.bytesDoneAt = now; state.tailFrom = shown; }
    const el = document.getElementById('progress-text');
    if (el) el.textContent = text(now);
    paint(fraction(now));
  }

  const planOf = (d) => ({ total: d.total, ready: d.ready > 0.05 && d.ready <= 1 ? d.ready : 0.7 });
  navigator.serviceWorker.addEventListener('message', (event) => {
    const d = event.data;
    if (!d || fallback) return;
    if (d.type === 'mwh-startup-plan' && d.total > 0) {
      state.plan = planOf(d);
    } else if (d.type === 'mwh-startup-progress') {
      state.loaded = d.loaded || 0;
      if (!state.plan && d.total > 0) state.plan = planOf(d);
    } else if (d.type === 'mwh-line') {
      // (the time left is measured anew once it is back)
      if (!d.down && lineAt >= 0) { state.samples = []; state.estimates = []; state.shownLeft = null; }
      lineAt = d.down ? performance.now() : -1;
    }
  });
  // the engine's ready marker (the page bridge's event; older names too): the face model's part starts here
  for (const name of ['ue-ready', 'ue-site-ready', 'ue-interactive']) {
    window.addEventListener(name, () => {
      if (!state.engineAt && !ready()) state.engineAt = performance.now();
      if (!state.bytesDoneAt && state.plan) { state.bytesDoneAt = state.engineAt; state.tailFrom = shown; }
    });
  }
  // the plan is asked for until the worker has answered (a first visit has no controlling worker for the first moments); without
  // one in some seconds the page's own cover comes back, its step list included. The clock starts with the load: the page's start gate opens
  // when the visitor has pressed Start under the storage question (Web/mwh-storage.js), however long they read it, and no worker is
  // registered before
  const startAsking = () => {
    const startedAt = performance.now();
    let workerAt = 0;
    const asker = setInterval(() => {
      if (state.plan || ready()) { clearInterval(asker); return; }
      const now = performance.now();
      const c = navigator.serviceWorker.controller;
      if (c && !workerAt) workerAt = now;
      if (workerAt ? now - workerAt > FALLBACK_MS : now - startedAt > NO_WORKER_MS) {
        clearInterval(asker);
        fallback = true;
        document.documentElement.classList.add('mwh-steps');
        return;
      }
      if (c) c.postMessage({ type: 'mwh-startup-plan?' });
    }, 400);
  };
  Promise.resolve(window.ueStartGate).then(startAsking, startAsking);
  // (until the cover lifts, or the page's own cover is back: refresh has nothing to do after either)
  const refresher = setInterval(() => { if (ready() || fallback) clearInterval(refresher); else refresh(); }, 400);
  // the start's own seconds, kept for this browser's next visit (from the bytes in to the cover lifting)
  const lifted = setInterval(() => {
    if (!ready()) return;
    clearInterval(lifted);
    // (not of a start that failed: the game lifts the cover for its card then, MwhPage::LiftCover)
    if (state.bytesDoneAt && !fallback && !window.mwhStartFailed) recordTail((performance.now() - state.bytesDoneAt) / 1000);
  }, 200);

  // The stock page asks for a value (its own easing, the engine's reports): while the plan holds (or is awaited) the bar is ours;
  // with no plan the stock bar is the page's again
  window.progressBar = function (value) {
    if (fallback || ready()) return stockBar(value);
    if (!active()) return;
    paint(fraction(performance.now()));
  };
  window.progressShow = function (message, value) {
    if (fallback || ready()) return stockShow(message, value);
    if (!active()) {
      const el = document.getElementById('progress-text');
      if (el) el.textContent = 'Loading the Creator...';
      return;
    }
    window.progressBar(value);
  };
})();
