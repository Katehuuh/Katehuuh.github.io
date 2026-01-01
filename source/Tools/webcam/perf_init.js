// Test init script (run_page.py --init-script): the browser main thread's health while the game runs, one console line every 5 s:
//   PERFMAIN {"t": s, "raf": frames, "med"/"p95"/"max": ms between animation frames, "over50": gaps over 50 ms,
//             "loaf": long animation frames (over 50 ms), "loafMs", "blockMs", "top": the scripts that ran longest in them (file:function=ms)}
// The game runs on a pthread, but the WebGPU RHI's calls and the page's own scripts run on the main thread: a main thread held by a
// script delays the game's frames. Nothing here changes the page.
(() => {
	if (window.top !== window) return;
	let win = null, last = 0;
	const reset = () => { win = { gaps: [], loaf: 0, loafMs: 0, blockMs: 0, bySrc: {} }; };
	reset();
	const raf = (t) => { if (last) win.gaps.push(t - last); last = t; requestAnimationFrame(raf); };
	requestAnimationFrame(raf);
	try {
		new PerformanceObserver((list) => {
			for (const e of list.getEntries()) {
				win.loaf++; win.loafMs += e.duration; win.blockMs += e.blockingDuration || 0;
				for (const s of e.scripts || []) {
					const k = String(s.sourceURL || '?').split('/').pop().split('?')[0].slice(0, 40) + ':' + String(s.sourceFunctionName || s.invoker || '').slice(0, 40);
					win.bySrc[k] = (win.bySrc[k] || 0) + s.duration;
				}
			}
		}).observe({ type: 'long-animation-frame', buffered: false });
	} catch (e) { console.log('PERFMAIN no long-animation-frame observer', String(e)); }
	setInterval(() => {
		const g = win.gaps.slice().sort((a, b) => a - b);
		const q = (p) => (g.length ? +g[Math.min(g.length - 1, Math.floor(p * g.length))].toFixed(1) : 0);
		const top = Object.entries(win.bySrc).sort((a, b) => b[1] - a[1]).slice(0, 6).map(([k, v]) => k + '=' + v.toFixed(0));
		console.log('PERFMAIN ' + JSON.stringify({ t: +(performance.now() / 1000).toFixed(1), raf: g.length, med: q(0.5), p95: q(0.95), max: g.length ? +g[g.length - 1].toFixed(1) : 0,
			over50: g.filter((x) => x > 50).length, loaf: win.loaf, loafMs: Math.round(win.loafMs), blockMs: Math.round(win.blockMs), top }));
		reset();
	}, 5000);
})();
