// Node test of the webcam's page module (mwh-webcam.mjs) and of the page code MwhWebcam.cpp starts and stops it with, on a fake camera, fake
// networks and fake files: no packages, no browser. node Web/test_webcam.mjs [case]
import { pathToFileURL, fileURLToPath } from 'url';
import { spawnSync } from 'child_process';
import path from 'path';
import fs from 'fs';

const here = path.dirname(fileURLToPath(import.meta.url)), MODULE = pathToFileURL(path.join(here, 'mwh-webcam.mjs')).href;
const CASES = ['lost', 'unplug', 'keep', 'keep0', 'hidden', 'sizes', 'network', 'glue', 'glue-fail', 'mirror', 'mirror-init'];
const which = process.argv[2];
if (!which) {
	let bad = 0;
	for (const c of CASES) {
		const r = spawnSync(process.execPath, [fileURLToPath(import.meta.url), c], { encoding: 'utf8' });
		if (r.status !== 0) bad++;
		console.log((r.status === 0 ? 'ok   ' : 'FAIL ') + c + (r.status === 0 ? '' : '\n' + r.stdout + r.stderr));
	}
	console.log(bad ? bad + ' of ' + CASES.length + ' failed' : 'all ' + CASES.length + ' passed');
	process.exit(bad ? 1 : 0);
}

const say = console.log;
let failed = 0;
const check = (ok, what, got) => { if (!ok) { failed++; say('  wrong:', what, 'got', got); } };
const wait = (ms) => new Promise((r) => setTimeout(r, ms));
const now = () => performance.timeOrigin + performance.now();
/** Waits for a state of the webcam (its word in the game's memory), two seconds at most */
const state = async (s) => { for (let k = 0; k < 400 && HEAP32[0] !== s; k++) await wait(5); };

// ---- a page: elements, a camera whose open tracks are counted, workers that say ready, files
const cams = [], workers = [], fetched = [];
let hideListeners = [], files = 'at once', waiting = [];
const el = () => ({ style: {}, setAttribute() {}, append() {}, remove() {}, play: async () => {}, pause() {}, videoWidth: 1280, videoHeight: 720 });
const open = () => cams.filter((c) => c.live).length;
const NAMES = ['jawOpen', 'jawOpenExtreme', 'mouthCornerPullL', 'eyeBlinkL', 'tongueOut', 'mouthLowerLipDepressL', 'mouthLowerLipDepressR'].map((n) => 'CTRL_expressions_' + n);
const TABLES = { raw_names: NAMES, gui_defaults: [0, 0, 0], gui_ranges: [[0, 1], [0, 1], [0, 1]], mappings: [[0, 0, 0, 1, 1, 0], [1, 2, 0, 1, 1, 0], [2, 3, 0, 1, 1, 0]], fixed: {},
	one_euro: { CTRL_expressions_eyeBlinkL: [5000, 5] }, rolling: { CTRL_expressions_jawOpen: 3, CTRL_expressions_mouthCornerPullL: 4 }, calibration: NAMES.slice(0, 4) };
let SIZES = { 'HeadPoseTracker.onnx': 8, 'GenericRigSolver.onnx': 8, 'FaceDetector.onnx': 8 };
function page(search) {
	globalThis.window = globalThis; window.isSecureContext = true;
	globalThis.document = { createElement: el, body: { appendChild() {} }, hidden: false, baseURI: 'http://x/',
		addEventListener(k, f) { hideListeners.push(f); }, removeEventListener(k, f) { hideListeners = hideListeners.filter((g) => g !== f); } };
	globalThis.addEventListener = () => {}; globalThis.location = { search };
	globalThis.Worker = class {
		constructor() { this.sent = []; this.live = true; workers.push(this); }
		postMessage(m) { this.sent.push(m.type); if (m.type === 'init') { this.init = m; setTimeout(() => this.onmessage({ data: { type: 'ready' } }), 5); } if (m.type === 'run') this.run = m.run; }
		terminate() { this.live = false; }
	};
	globalThis.MediaStreamTrackProcessor = class { constructor() { this.readable = {}; } };
	Object.defineProperty(globalThis, 'navigator', { configurable: true, value: { gpu: { requestAdapter: async () => ({ features: new Set(['shader-f16']), info: {} }) }, mediaDevices: { getUserMedia: async () => {
		const t = { live: true, stop() { this.live = false; }, addEventListener(k, f) { if (k === 'ended') this.ended = f; }, getSettings: () => ({}), label: 'fake' };
		cams.push(t); return { getTracks: () => [t], getVideoTracks: () => [t] };
	} } } });
	globalThis.fetch = (u, o) => {
		const n = String(u).split('/').pop(); fetched.push(n);
		const answer = () => new Response(n === 'webcam_tables.json' ? JSON.stringify(TABLES) : n === 'webcam_assets.json' ? JSON.stringify({ sizes: SIZES }) : Uint8Array.from({ length: 8 }, (_, i) => i + 1));
		if (n.endsWith('.json') || files === 'at once') return Promise.resolve(answer());
		return new Promise((resolve, reject) => { waiting.push(() => resolve(answer())); if (o && o.signal) o.signal.addEventListener('abort', () => reject(new DOMException('aborted', 'AbortError'))); });
	};
	console.log = () => {};
}
const hide = (on) => { document.hidden = on; for (const f of [...hideListeners]) f(); };
const mem = new ArrayBuffer(65536), HEAP32 = new Int32Array(mem), HEAPF32 = new Float32Array(mem), HEAPU8 = new Uint8Array(mem);
const make = async (extra) => { const m = await import(MODULE); return [m, m.create({ box: 0, base: 'http://x/', body: false, calibrationMs: 1000, mem: () => ({ i32: HEAP32, f32: HEAPF32, u8: HEAPU8 }), ...extra })]; };
const value = (n) => HEAPF32[64 + NAMES.indexOf('CTRL_expressions_' + n)];
let t = 0, n = 0;
/** One solved frame to the page (gui null: no face), as the last worker's */
function frame(gui, tongue, run) {
	const w = workers[workers.length - 1];
	t = t || now(); t += 1000 / 30; n++;
	const msg = { type: 'frame', run: run || w.run, cap: t, start: t, done: t, timing: { grab: 0, det: 0, head: 0, solve: 0, total: 0 }, score: gui ? 0.95 : 0, lost: !gui, far: false, eye: 150, gui: Float32Array.from(gui || [0, 0, 0]) };
	if (gui && n % 2 === 0) msg.tongue = [tongue || 0];
	w.onmessage({ data: msg });
}

if (which === 'lost') {
	page(''); const [m, cam] = await make();
	cam.start(); await state(m.STATE.Calibrating);
	for (let k = 0; k < 45; k++) frame([0, 0, 0]);
	check(HEAP32[0] === m.STATE.Live, 'live after the neutral face', HEAP32[0]);
	for (let k = 0; k < 40; k++) frame([0.8, 0.9, 0], 0.95);
	const smile = value('mouthCornerPullL');
	check(smile > 0.8 && value('tongueOut') > 0.6, 'smile and tongue out', [smile, value('tongueOut')]);
	for (let k = 0; k < 5; k++) frame(null);
	frame([0.8, 0.9, 0], 0.95);
	check(value('mouthCornerPullL') > 0.95 * smile && value('tongueOut') > 0.6, 'missed for 0.17 s: it goes on from the pose held', [value('mouthCornerPullL'), value('tongueOut')]);
	for (let k = 0; k < 10; k++) frame([0.8, 0.9, 0], 0.95);
	for (let k = 0; k < 90; k++) frame(null);
	check(value('mouthCornerPullL') === 0 && value('tongueOut') === 0, 'lost for 3 s: the neutral face', value('mouthCornerPullL'));
	let before = 0, most = 0, worst = 0;
	for (let k = 0; k < 15; k++) { frame([0, 0, 0.9], 0.02); most = Math.max(most, value('tongueOut'), value('mouthCornerPullL'), value('jawOpen')); worst = Math.max(worst, value('eyeBlinkL') - before); before = value('eyeBlinkL'); }
	check(most < 0.01, 'found again: nothing of the smile, the jaw or the tongue of before', most);
	check(before > 0.8, 'the new expression is there after half a second', before);
	check(worst < 0.2, 'and came in over a third of a second', worst);
	for (let k = 0; k < 40; k++) frame([0.8, 0.9, 0], 0.95);
	for (let k = 0; k < 22; k++) frame(null);   // (0.7 s: the held pose is half gone)
	const shown = value('mouthCornerPullL'); frame([0, 0, 0], 0);
	check(shown > 0.2 && shown < 0.8 && Math.abs(value('mouthCornerPullL') - shown) < 0.12, 'found again in the middle of the way to neutral: on from what is shown', [shown, value('mouthCornerPullL')]);
} else if (which === 'unplug') {
	page(''); files = 'later'; const [m, cam] = await make();
	cam.start(); await state(m.STATE.Loading); await wait(20);
	check(HEAP32[0] === m.STATE.Loading, 'loading', HEAP32[0]);
	cams[0].ended(); await wait(30);
	check(HEAP32[0] === m.STATE.Error && HEAP32[1] === m.ERROR.Lost, 'the camera is what was lost, not the files', [HEAP32[0], HEAP32[1]]);
} else if (which === 'keep' || which === 'keep0') {
	page(which === 'keep' ? '' : '?mwhcam_keep=0'); const [m, cam] = await make();
	cam.start(); await state(m.STATE.Calibrating);
	for (let k = 0; k < 45; k++) frame([0.1, 0, 0]);
	const loads = fetched.length;
	cam.stop(); await wait(5);
	check(open() === 0 && HEAP32[0] === m.STATE.Off, 'Stop lets the camera go', [open(), HEAP32[0]]);
	const first = workers[0].run;
	cam.start(); await state(m.STATE.Calibrating);
	check(HEAP32[0] === m.STATE.Calibrating && open() === 1, 'the second start runs', [HEAP32[0], open()]);
	if (which === 'keep0') { check(workers.length === 2 && !workers[0].live && fetched.length === 2 * loads, 'keep 0: loaded again', [workers.length, fetched.length, loads]); }
	else {
		check(workers.length === 1 && fetched.length === loads, 'no file, no worker made again', [workers.length, fetched.length, loads]);
		check(workers[0].sent.join() === 'init,run,frames,pause,run,frames', 'the worker is told', workers[0].sent.join());
		check(HEAP32[4] > 0, 'the names are there again', HEAP32[4]);
		frame([1, 1, 1], 0, first); check(HEAP32[3] === 0, 'a frame of the run before is not taken', HEAP32[3]);
		for (let k = 0; k < 45; k++) frame([0, 0, 0]);
		check(HEAP32[0] === m.STATE.Live, 'live', HEAP32[0]);
		cams[1].ended(); check(HEAP32[1] === m.ERROR.Lost && workers[0].live, 'a camera unplugged leaves the solver', HEAP32[1]);
		workers[0].onmessage({ data: { type: 'error', text: 'the graphics device was lost' } });
		check(!workers[0].live, 'a solver that fails while it waits is let go', workers[0].live);
		cam.start(); await state(m.STATE.Calibrating);
		check(workers.length === 2 && HEAP32[0] === m.STATE.Calibrating, 'and loaded anew', [workers.length, HEAP32[0]]);
		workers[1].onmessage({ data: { type: 'error', text: 'solve: x' } });
		check(HEAP32[1] === m.ERROR.Run && !workers[1].live, 'a solver that failed is not kept', HEAP32[1]);
	}
} else if (which === 'hidden') {
	const real = setTimeout; globalThis.setTimeout = (f, ms, ...a) => real(f, ms === 5000 ? 50 : ms, ...a);
	page(''); files = 'later'; const [m, cam] = await make();
	cam.start(); await state(m.STATE.Loading); await wait(20);
	hide(true); await wait(100);
	check(HEAP32[0] === m.STATE.Loading && open() === 0, 'hidden while the files load: only the camera is let go', [HEAP32[0], open()]);
	for (const f of waiting.splice(0)) f();
	await wait(60);
	check(open() === 0 && workers.length === 1 && HEAP32[0] === m.STATE.Loading, 'loaded, and the camera waits for the tab', [open(), workers.length, HEAP32[0]]);
	hide(false); await wait(40);
	check(open() === 1 && HEAP32[0] === m.STATE.Calibrating, 'back: the camera opens and the webcam runs', [open(), HEAP32[0]]);
	hide(true); await wait(100);
	check(open() === 0 && HEAP32[0] === m.STATE.Off && HEAP32[1] === m.ERROR.Hidden, 'hidden while it runs: turned off', [open(), HEAP32[0], HEAP32[1]]);
	hide(false); cam.start(); await wait(40);
	check(HEAP32[0] === m.STATE.Calibrating && workers.length === 1, 'started again without a load', HEAP32[0]);
	cam.stop(); workers[0].onmessage({ data: { type: 'error', text: 'x' } });
	cam.start(); await wait(30); hide(true); await wait(100);
	for (const f of waiting.splice(0)) f();
	await wait(40); cam.stop(); hide(false); await wait(40);
	check(open() === 0 && HEAP32[0] === m.STATE.Off, 'a Stop while it waits for the tab', [open(), HEAP32[0]]);
} else if (which === 'sizes') {
	// (the sizes the page is told: right, too large, too small, none)
	SIZES = { 'HeadPoseTracker.onnx': 8, 'GenericRigSolver.onnx': 100, 'FaceDetector.onnx': 3 };
	page(''); const [m, cam] = await make(); cam.start(); await state(m.STATE.Calibrating);
	const init = workers[0].init;
	for (const b of [...Object.values(init.models), init.wasm]) check(b.byteLength === 8 && new Uint8Array(b).join() === '1,2,3,4,5,6,7,8', 'the file whole', new Uint8Array(b).join());
} else if (which === 'network') {
	// (what a library in the worker may read: addresses made there, nothing else)
	const m = await import(MODULE), asked = [];
	class Xhr { open(how, url) { asked.push(String(url)); } }
	const scope = { fetch: async (u) => { asked.push(String(u.url || u)); return 'read'; }, XMLHttpRequest: Xhr, WebSocket: 1 };
	m.noNetwork(scope);
	const get = (u, o) => scope.fetch(u, o).then((r) => r, () => 'refused'), xhr = (u) => { try { new Xhr().open('GET', u); return 'read'; } catch (e) { return 'refused'; } };
	const got = [await get('blob:http://x/1'), await get(new URL('data:text/plain,x')), await get({ url: 'blob:http://x/2' }), xhr('blob:http://x/3')];
	check(got.join() === 'read,read,read,read' && asked.length === 4, 'the addresses made in the worker are read', got);
	const out = [await get('https://odml.pa.googleapis.com/v1/log', { method: 'POST' }), await get({ url: 'https://x/y' }), await get('mwh-webcam.mjs'), await get(new URL('http://x/blob:')), xhr('https://x/z')];
	check(out.every((v) => v === 'refused') && asked.length === 4 && scope.WebSocket === undefined, 'nothing else is', [out, asked]);
} else if (which === 'glue' || which === 'glue-fail') {
	// the page code inside MwhWebcam.cpp, taken out of the source: each block up to its closing brace
	const cpp = fs.readFileSync(path.join(here, '..', 'Source', 'MetaWebHuman', 'MwhWebcam.cpp'), 'utf8'), blocks = [];
	for (let at = cpp.indexOf('MAIN_THREAD_ASYNC_EM_ASM({'); at >= 0; at = cpp.indexOf('MAIN_THREAD_ASYNC_EM_ASM({', at + 1)) {
		const from = cpp.indexOf('{', at); let depth = 0, to = from;
		do { if (cpp[to] === '{') depth++; else if (cpp[to] === '}') depth--; to++; } while (depth);
		blocks.push(cpp.slice(from + 1, to - 1));
	}
	const run = (has, ...a) => {
		while (a.length < 6) a.push(0);
		const code = blocks.find((b) => b.includes(has)).replace(/\bimport\(/g, '__import(');
		new Function('$0', '$1', '$2', '$3', '$4', '$5', 'HEAP32', 'HEAPF32', 'HEAPU8', 'UTF8ToString', '__import', code)(...a, HEAP32, HEAPF32, HEAPU8, () => 'P/', load);
	};
	page('');
	const asked = []; let fail = which === 'glue-fail';
	const load = async (u) => { asked.push(u); await wait(40); if (fail) throw new Error('no connection'); return import(MODULE); };
	// (what the game's side writes itself before the page is called: MwhWebcam.cpp, Start and Stop)
	const start = () => { HEAP32[1] = 0; HEAP32[0] = 1; run('mwhCamLoad', 0, 0, 1, 1, 1, 0); }, stop = () => { HEAP32[0] = 0; run('mwhCam.stop'); }, mirror = (on) => run('setMirror($0', on ? 1 : 0);
	console.error = () => {};
	if (which === 'glue-fail') {
		start(); await wait(80); check(HEAP32[0] === 7 && HEAP32[1] === 7, 'a module that does not come is said', [HEAP32[0], HEAP32[1]]);
		start(); stop(); await wait(80); check(HEAP32[0] === 0, 'not to one who left meanwhile', HEAP32[0]);
		fail = false; start(); await wait(120);
		check(asked.length === 3 && new Set(asked).size === 3, 'asked for under another address each time', asked.join(' '));
		check(open() === 1 && HEAP32[0] === 3, 'and it runs', [open(), HEAP32[0]]);
	} else {
		start(); stop(); await wait(120); check(cams.length === 0, 'the panel left before the module came: no camera', cams.length);
		delete window.mwhCam; window.mwhCamLoad = null; asked.length = 0;
		start(); start(); await wait(120); check(asked.length === 1 && cams.length === 1 && open() === 1, 'two starts: one module, one camera', [asked.length, cams.length, open()]);
		stop(); await wait(20); check(open() === 0 && HEAP32[0] === 0, 'Stop ends it', [open(), HEAP32[0]]);
		delete window.mwhCam; window.mwhCamLoad = null;
		start(); stop(); start(); mirror(false); await wait(120); check(open() === 1, 'on, off, on: on', open());
		check(workers[workers.length - 1].init.mirror === false, 'a Mirror clicked meanwhile holds', workers[workers.length - 1].init.mirror);
		stop(); await wait(20); check(open() === 0, 'and off', open());
	}
} else {
	// ---- the worker itself, on fake networks (a tensor's buffer read after its end throws, as onnxruntime's does): Mirror at every moment of a frame
	globalThis.Blob = class { constructor(p) { this.p = p; } };
	URL.createObjectURL = (b) => 'data:text/javascript;charset=utf-8,' + encodeURIComponent(b.p.join(''));
	globalThis.GPUBufferUsage = globalThis.GPUTextureUsage = new Proxy({}, { get: () => 1 }); globalThis.GPUMapMode = { READ: 1 };
	globalThis.WorkerGlobalScope = class { static [Symbol.hasInstance]() { return true; } };
	globalThis.self = globalThis; globalThis.name = 'mwh-webcam';
	const posts = []; globalThis.postMessage = (m) => posts.push(m);
	let cropMirror = -1;
	globalThis.__wait = wait;
	globalThis.__buf = (size) => ({ size, data: new Float32Array(size / 4), mapAsync: () => wait(4), getMappedRange() { return this.data.buffer; }, unmap() {} });
	globalThis.__device = { createComputePipeline: () => ({ getBindGroupLayout: () => 0 }), createShaderModule: () => 0, createBuffer: (d) => __buf(d.size), createTexture: () => ({ createView: () => ({}), destroy() {} }), createBindGroup: () => 0,
		createCommandEncoder: () => ({ beginComputePass: () => ({ setPipeline() {}, setBindGroup() {}, dispatchWorkgroups() {}, end() {} }), copyBufferToBuffer(a, x, b, at, size) { b.data.set(a.data.subarray(0, size / 4), at / 4); }, finish: () => 0 }),
		queue: { writeBuffer(b, o, u) { cropMirror = new Uint32Array(u)[13]; }, submit() {}, copyExternalImageToTexture() {} } };
	const lib = `
class Tensor { constructor(type, data, dims) { this.data = data; this.dims = dims; } get gpuBuffer() { if (this.gone) throw new Error('The tensor is disposed.'); return this.b; } dispose() { this.gone = true; }
	static fromGpuBuffer(b, o) { const t = new Tensor('', null, o.dims); t.b = b; return t; } }
const make = (n, fill, dims) => { const t = new Tensor('', null, dims); t.b = __buf(n * 4); if (fill) fill(t.b.data); return t; };
const face = (d) => { for (let i = 0; i < d.length / 2; i++) { d[i * 2] = 0.3 * Math.sin(i); d[i * 2 + 1] = 0.3 * Math.cos(i * 1.7); } d[894 * 2] = -0.2; d[894 * 2 + 1] = 0; d[924 * 2] = 0.2; d[924 * 2 + 1] = 0; };
const InferenceSession = { async create(bytes) { const kind = bytes[0]; return { async run() {
	await __wait(2);
	if (kind === 1) return { landmarks: make(3146, face, [1, 3146]), score: make(1, (d) => { d[0] = globalThis.__score; }, [1, 1]), head_pose: make(9, null, [1, 9]) };
	if (kind === 2) return { controls: make(174, null, [1, 174]) };
	return { output: { data: new Float32Array([0, 0.9]), dims: [1, 1, 2] }, 865: { data: new Float32Array([0.3, 0.3, 0.7, 0.8]) } }; } }; } };
export { Tensor, InferenceSession };
export const env = { wasm: {}, webgpu: { device: __device } };`;
	globalThis.__score = 0.95;
	await import(MODULE);
	const give = () => self.onmessage({ data: { type: 'bitmap', cap: now(), bitmap: { width: 1280, height: 720, close() {} } } });
	const errors = () => posts.filter((p) => p.type === 'error').map((p) => p.text.split('\n').slice(0, 2).join(' ')).join();
	self.onmessage({ data: { type: 'init', lib, mjs: '', wasm: null, mirror: true, maxFps: 1000, headEvery: which === 'mirror' ? 1 : 2, forceDetect: false,
		models: { HeadPoseTracker: new Uint8Array([1]).buffer, GenericRigSolver: new Uint8Array([2]).buffer, FaceDetector: new Uint8Array([3]).buffer } } });
	if (which === 'mirror-init') self.onmessage({ data: { type: 'mirror', on: false } });
	while (!posts.some((p) => p.type === 'ready' || p.type === 'error')) await wait(2);
	if (which === 'mirror-init') {
		for (let k = 0; k < 5; k++) { give(); await wait(20); }
		check(cropMirror === 0, 'a Mirror clicked while the networks are made holds', cropMirror);
	} else {
		const timer = setInterval(give, 3);
		let on = true;
		for (let k = 0; k < 120 && !errors(); k++) { await wait(3 + Math.random() * 12); on = !on; self.onmessage({ data: { type: 'mirror', on } }); }
		check(!errors(), 'Mirror clicked 120 times', errors());
		for (let k = 0; k < 40 && !errors(); k++) { __score = 0.1; await wait(Math.random() * 12); __score = 0.95; await wait(Math.random() * 25); }
		check(!errors(), 'the face lost 40 times', errors());
		posts.length = 0; await wait(150);
		check(posts.some((p) => p.type === 'frame' && !p.lost), 'faces are solved', posts.length);
		self.onmessage({ data: { type: 'pause' } }); clearInterval(timer); await wait(5); posts.length = 0; await wait(40);
		check(posts.length === 0, 'nothing comes after a pause', posts.length);
		self.onmessage({ data: { type: 'run', run: 7, mirror: false, maxFps: 1000 } });
		for (let k = 0; k < 5; k++) { give(); await wait(20); }
		check(!errors() && posts.some((p) => p.type === 'frame' && !p.lost && p.run === 7) && cropMirror === 0, 'and a new run starts', [errors(), posts.length, cropMirror]);
	}
}
process.exit(failed ? 1 : 0);
