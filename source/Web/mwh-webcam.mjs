// The browser side of the Rig & Animate panel's Webcam (Docs/WEBCAM_ROUND.md): Epic's MetaHuman Animator realtime face solver, run
// in the page. It is loaded only when the visitor turns the webcam on (never in the first view); nothing here leaves the browser:
// the camera's frames are read into memory, solved, and dropped (no upload, no storage, no recording).
//
//  camera (getUserMedia) -> frame -> [face detector, only while no face is tracked] -> head pose + 1573 landmarks (256x256 crop)
//  -> solver (512x256 crop from the landmarks) -> 174 GUI controls -> 251 raw rig controls (CTRL_expressions_*) -> neutral
//  calibration -> smoothing -> the page's shared memory (the game reads it each frame and drives the face rig as a face clip does)
//
// Two threads (Docs/WEBCAM_ROUND.md 12). The networks run in a dedicated module Worker (this same file, started from its own bytes):
// the camera's frames go to it as a stream (Chrome's MediaStreamTrackProcessor; elsewhere a picture per camera frame), it solves them
// and posts the 174 GUI controls. The page's main thread, which also runs the game's WebGPU calls, keeps only the cheap steps after
// them (the GUI-to-raw table, the neutral face, the smoothing, the shared memory) and the self-view, which the browser draws from the
// camera itself.
// In the worker everything stays on the GPU (onnxruntime's own device): the frame is copied into a texture, the crops are made by a
// compute shader (WARP_WGSL) straight into the networks' input buffers, the solver's crop from the head network's landmarks without a
// trip to the CPU, and one read per frame brings back the controls, landmarks and score. The GPU is shared with the game's frames and a
// read waits behind them, so up to MAX_IN_FLIGHT frames are sent before the first is back, and the head network runs on every
// HEAD_EVERY-th frame of a tracked face (the solver on every frame): less GPU time, the same accuracy on the ground-truth clip. The face
// detector runs on the CPU (onnxruntime's wasm provider): on WebGPU 53 of its nodes fell back to the CPU, 190 ms a run against 38 ms.
//
// The three networks are Epic's (MetaHumanCoreTech's FaceDetector, HeadPoseTracker and GenericRigSolver, run with onnxruntime-web
// on WebGPU); the crops, the detector's box filter, the landmark-driven crops, the GUI-to-raw table, the calibration and the
// smoothing are Epic's engine code (HyprsenseRealtimeNode, GuiToRawControlsUtils, MetaHumanRealtimeCalibration and
// MetaHumanRealtimeSmoothing, plugin MetaHumanCoreTech and MetaHumanPipelineCore), written again here step for step; their numbers
// are read from the engine's source by Tools/webcam/make_tables.py (webcam_tables.json). Not ported: the head's translation and
// rotation (face only), the angle limits, the stabilisation of the head (they feed the head pose, which this does not use).
//
// Memory shared with the game (words of 32 bits from `box`; the game's MwhWebcam.cpp reads the same layout):
//   0 state   1 error   2 percent (loading)   3 frame counter   4 length of the names (bytes)   6 confidence (f32)   7 solve ms (f32)
//   8 latency ms (f32)   9 solver fps (f32)   10 frame-to-memory ms (f32)   11 number of controls   12 time of the last write (f64, ms since the epoch)
//   14 calibration percent
//   64 .. 64 + 251: the raw controls (f32, 0 to 1);   byte 2048 ..: the control names, one per line (UTF-8)
export const STATE = { Off: 0, Asking: 1, Loading: 2, Calibrating: 3, Live: 4, NoFace: 5, TooFar: 6, Error: 7 };
export const ERROR = { None: 0, NoCamera: 1, Denied: 2, Busy: 3, NoWebGpu: 4, NoShaderF16: 5, Insecure: 6, Assets: 7, Run: 8, Hidden: 10, Lost: 11 };   // (9 is the game's: Unsupported)
/** A running camera that sends no frame for this long is taken as lost (ERROR.Lost) */
const FRAME_WAIT_MS = 3000;

const SQRT2 = Math.SQRT2;
const HEAD = 256, SOLVER_W = 256, SOLVER_H = 512, DETECTOR = 300, MOUTH = 48;
// The head network's landmarks this file reads by number: the outer lip line (56 points: the left corner, over the upper lip to the right corner
// at 28, under the lower lip back) and the eyes' outer corners (Epic's anchors for the face's size and the solver's level crop)
const LIPS = 838, LIP_COUNT = 56, EYE_A = 838 + 56, EYE_B = 838 + 86;
const BINS = 32;            // the tongue check's luminance bins (mouthStats)
// A face is too small to solve (STATE.TooFar) when the eyes' outer corners are fewer pixels apart than this. Epic's node says too far under
// a tenth of the picture's width (128 pixels at 1280), "an arbitrary indicator"; its solver follows a face down to about FAR_PX
// (Docs/CYCLE4.md, Face details)
const FAR_PX = 16;
const WORDS = { state: 0, error: 1, percent: 2, frame: 3, namesLen: 4, confidence: 6, solveMs: 7, latencyMs: 8, fps: 9, grabMs: 10, count: 11, writtenAt: 12, calibration: 14, values: 64 };
const NAMES_AT = 2048;
// The body (with the face; setBody(false) is a test): its block from byte 16384 (word 4096), the game's MwhWebcam.cpp reads the same layout: 0 a sequence count (odd while it changes)
//   1 state (BODY_STATE)   2 error   3 percent (loading)   4 samples written   5 fps (f32)   6 camera frame to memory ms (f32)   7 pose ms (f32)
//   8 hands ms (f32)   9 hands seen (bit 0 the person's left, bit 1 the right)   10 the picture's width over height (f32)   11 a body found
//   12 the frame's arrival (f64, ms since the epoch)   16: the body's 33 points (x, y, z metres, visibility)   148: the same in the picture
//   (x, y 0 to 1, z, visibility)   280: the hands' 2 x 21 points (x, y, z metres; the left hand first)   406: the same in the picture (x, y, z)
const BODY_WORD = 4096;
const BW = { seq: 0, state: 1, error: 2, percent: 3, frames: 4, fps: 5, latency: 6, poseMs: 7, handsMs: 8, hands: 9, aspect: 10, found: 11, cap: 12, world: 16, image: 148, handWorld: 280, handImage: 406 };
export const BODY_STATE = { Off: 0, Loading: 1, Live: 2, NoBody: 3, Error: 4 };
const HEAD_EVERY = 2;      // the head network runs on every second frame of a tracked face (the solver on every frame, cropped from the newest landmarks)
const MAX_IN_FLIGHT = 2;   // camera frames sent to the GPU and not back yet (the solver keeps the camera's rate while each waits behind the game's frames)
const PREVIEW_W = 224;     // the self-view's width in pixels
const HIDDEN_MS = 5000;    // a tab that stays hidden this long turns the camera off
const STOPPED = new Error('stopped');   // thrown inside an old run that notices a Stop (never shown)
const why = (x) => (x && x.stack) || x;   // an error's text for the console

// ---------------------------------------------------------------------------------------------------------------------------
// Epic's image steps (HyprsenseUtils.cpp)

/** The map from a crop's pixels to the image's, for a box [x1 y1 x2 y2] (0 to 1 of the image): GetTransformFromBbox with no rotation or flip */
function bboxTransform(b, w, h, size, kind) {
	const X = b[0] * w, Y = b[1] * h, W = (b[2] - b[0]) * w, H = (b[3] - b[1]) * h;
	const cx = X + 0.5 * W, cy = Y + 0.5 * H;
	let sx, sy;
	if (kind === 'detector') { sx = W; sy = H; }
	else { sx = Math.sqrt(W * W + H * H) * 256 / 192; sy = sx; }
	return [sx / size, 0, cx - 0.5 * sx, 0, sy / size, cy - 0.5 * sy];
}

/**
 * WarpAffineBilinear on the GPU: one crop of the camera frame (a texture) into a network's input, planar RGB floats (the detector's
 * (v - 127) / 128, the others' (v / 255 - 0.5) sqrt 2), outside the frame black; the same steps as Epic's (bilinear weights, the sum
 * truncated to an integer level). Mirror reads the frame flipped. The solver's crop can be made here from the head network's landmarks
 * (GetTransformFromPoints with the stable crop, the landmarks mapped by the head crop's map), so the landmarks need not come back to the
 * CPU between the two networks. Uniform: m (the crop's map, or the head crop's when made from landmarks), sizes (crop w h, frame w h),
 * flags (detector, mirror, from landmarks).
 */
const WARP_WGSL = /* wgsl */ `
struct P { m: array<vec4<f32>, 2>, size: vec4<u32>, flags: vec4<u32> };
@group(0) @binding(0) var frame: texture_2d<f32>;
@group(0) @binding(1) var<storage, read_write> dst: array<f32>;
@group(0) @binding(2) var<uniform> p: P;
@group(0) @binding(3) var<storage, read> lm: array<f32>;

fn given(i: u32) -> f32 { return p.m[i / 4u][i % 4u]; }
fn headPoint(i: u32) -> vec2<f32> {
	let x = (lm[i * 2u] + 0.5) * 256.0; let y = (lm[i * 2u + 1u] + 0.5) * 256.0;
	return vec2<f32>(given(0u) * x + given(1u) * y + given(2u), given(3u) * x + given(4u) * y + given(5u));
}
fn level(x: i32, y: i32) -> vec3<f32> {
	var c = x;
	if (p.flags.y == 1u) { c = i32(p.size.z) - 1 - x; }
	return round(textureLoad(frame, vec2<i32>(c, y), 0).rgb * 255.0);
}
@compute @workgroup_size(16, 16)
fn main(@builtin(global_invocation_id) id: vec3<u32>) {
	let tw = p.size.x; let th = p.size.y;
	if (id.x >= tw || id.y >= th) { return; }
	var m = array<f32, 6>(given(0u), given(1u), given(2u), given(3u), given(4u), given(5u));
	if (p.flags.z == 1u) {
		let p1 = headPoint(894u); let p2 = headPoint(924u);
		let angle = atan2(p2.y - p1.y, p2.x - p1.x);
		let ca = cos(-angle); let sa = sin(-angle);
		let e1 = headPoint(835u); let e2 = headPoint(837u);
		let a = vec2<f32>(e1.x * ca - e1.y * sa, e1.x * sa + e1.y * ca);
		let b = vec2<f32>(e2.x * ca - e2.y * sa, e2.x * sa + e2.y * ca);
		let pivotY = (a.y + b.y) * 0.5; let dist = b.x - a.x;
		let xoff = trunc(0.08 * dist); let yoff = trunc(0.83 * dist); let height = trunc(1.65 * dist);
		let minX = a.x - xoff; let maxX = b.x + xoff; let minY = pivotY - yoff; let maxY = pivotY + height;
		let cx = (minX + maxX) * 0.5; let cy = (minY + maxY) * 0.5; let scale = f32(tw) / (maxX - minX);
		let tx = f32(tw) * 0.5 - scale * cx; let ty = f32(th) * 0.5 - scale * cy;
		let c2 = cos(angle) / scale; let s2 = sin(angle) / scale;
		m = array<f32, 6>(c2, -s2, -(c2 * tx - s2 * ty), s2, c2, -(s2 * tx + c2 * ty));
	}
	let c = f32(id.x); let r = f32(id.y);
	let X = m[0] * c + m[1] * r + m[2]; let Y = m[3] * c + m[4] * r + m[5];
	let x1 = floor(X); let x2 = ceil(X); let y1 = floor(Y); let y2 = ceil(Y);
	let detector = p.flags.x == 1u;
	var v = vec3<f32>(select(-0.5 * ${SQRT2}, -127.0 / 128.0, detector));
	if (0.0 <= x1 && x2 < f32(p.size.z) && 0.0 <= y1 && y2 < f32(p.size.w)) {
		let wx1 = x2 - X; let wx2 = 1.0 - wx1; let wy1 = y2 - Y; let wy2 = 1.0 - wy1;
		let s = floor(wx1 * wy1 * level(i32(x1), i32(y1)) + wx2 * wy1 * level(i32(x2), i32(y1)) + wx1 * wy2 * level(i32(x1), i32(y2)) + wx2 * wy2 * level(i32(x2), i32(y2)));
		v = select((s / 255.0 - 0.5) * ${SQRT2}, (s - 127.0) / 128.0, detector);
	}
	let n = tw * th; let i = id.y * tw + id.x;
	dst[i] = v.x; dst[n + i] = v.y; dst[2u * n + i] = v.z;
}`;

/** HardNMS: the boxes over the score, best first, with the overlapping ones dropped */
function hardNms(scores, boxes, count, iouMax, probMin) {
	const list = [];
	for (let i = 0; i < count; i++) {
		const s = scores[i * 2 + 1];
		if (s > probMin) { const x1 = boxes[i * 4], y1 = boxes[i * 4 + 1], x2 = boxes[i * 4 + 2], y2 = boxes[i * 4 + 3]; list.push({ s, x1, y1, x2, y2, area: (x2 - x1) * (y2 - y1) }); }
	}
	list.sort((a, b) => b.s - a.s);
	const iou = (a, b) => {
		const w = Math.max(0, Math.min(a.x2, b.x2) - Math.max(a.x1, b.x1) + 0.01), h = Math.max(0, Math.min(a.y2, b.y2) - Math.max(a.y1, b.y1) + 0.01);
		return w * h / (a.area + b.area - w * h);
	};
	for (let i = 0; i < list.length; i++) for (let j = i + 1; j < list.length;) { if (iou(list[i], list[j]) > iouMax) list.splice(j, 1); else j++; }
	return list;
}

/**
 * GetTransformFromPoints: the head crop that follows the tracked landmarks (their box, turned so the eye line is level); the map from the crop's
 * pixels to the image's. (The solver's stable crop is the same steps on the GPU: WARP_WGSL.)
 */
function pointsTransform(pts, sw, sh) {
	const angle = Math.atan2(pts[EYE_B * 2 + 1] - pts[EYE_A * 2 + 1], pts[EYE_B * 2] - pts[EYE_A * 2]);
	const ca = Math.cos(-angle), sa = Math.sin(-angle);
	let minX = Infinity, maxX = -Infinity, minY = Infinity, maxY = -Infinity;
	for (let i = 0; i < pts.length; i += 2) { const x = pts[i] * ca - pts[i + 1] * sa, y = pts[i] * sa + pts[i + 1] * ca; if (x < minX) minX = x; if (x > maxX) maxX = x; if (y < minY) minY = y; if (y > maxY) maxY = y; }
	const cx = (minX + maxX) * 0.5, cy = (minY + maxY) * 0.5;
	const W = maxX - minX, H = maxY - minY;
	const scale = sw / (Math.sqrt(W * W + H * H) * 256 / 192);
	// image -> crop: p' = scale * R(-angle) p + (size / 2 - scale * c); the crop -> image map is its inverse
	const tx = sw / 2 - scale * cx, ty = sh / 2 - scale * cy;
	const c2 = Math.cos(angle) / scale, s2 = Math.sin(angle) / scale;
	return [c2, -s2, -(c2 * tx - s2 * ty), s2, c2, -(s2 * tx + c2 * ty)];
}

// ---------------------------------------------------------------------------------------------------------------------------
// The tongue check's picture (ours, not Epic's: Docs/CYCLE4.md, Face details)

/** The mouth's picture: a square twice the mouth's width around the outer lip line, not turned (the shares measured in it need no level); the map from its pixels to the image's */
function mouthMap(pts) {
	let cx = 0, cy = 0;
	for (let i = LIPS; i < LIPS + LIP_COUNT; i++) { cx += pts[i * 2]; cy += pts[i * 2 + 1]; }
	cx /= LIP_COUNT; cy /= LIP_COUNT;
	const side = 2 * Math.hypot(pts[LIPS * 2] - pts[(LIPS + 28) * 2], pts[LIPS * 2 + 1] - pts[(LIPS + 28) * 2 + 1]);
	return [side / MOUTH, 0, cx - side / 2, 0, side / MOUTH, cy - side / 2];
}

/**
 * The mouth's numbers for the tongue check, from its picture (the planar RGB of WARP_WGSL, crop map m) and the frame's landmarks: [0] the
 * area inside the outer lip line over the eyes' distance squared; [1 ..] the pixels inside it by luminance in BINS bins; [1 + BINS ..] the
 * pale ones among them (teeth) by luminance. A scan line fill of the lip line: about 10 microseconds. (The result is new: it is posted.)
 */
const lipX = new Float32Array(LIP_COUNT), lipY = new Float32Array(LIP_COUNT), crossings = [];
const ascending = (a, b) => a - b;
function mouthStats(crop, m, pts) {
	const n = MOUTH * MOUTH, out = new Float32Array(1 + 2 * BINS);
	const px = lipX, py = lipY, xs = crossings;
	let area = 0;
	for (let k = 0; k < LIP_COUNT; k++) {
		const a = (LIPS + k) * 2, b = (LIPS + (k + 1) % LIP_COUNT) * 2;
		area += pts[a] * pts[b + 1] - pts[b] * pts[a + 1];
		px[k] = (pts[a] - m[2]) / m[0]; py[k] = (pts[a + 1] - m[5]) / m[4];
	}
	const eye = Math.hypot(pts[EYE_A * 2] - pts[EYE_B * 2], pts[EYE_A * 2 + 1] - pts[EYE_B * 2 + 1]);
	out[0] = Math.abs(area) / 2 / (eye * eye);
	for (let r = 0; r < MOUTH; r++) {
		xs.length = 0;
		for (let k = 0; k < LIP_COUNT; k++) {
			const j = (k + 1) % LIP_COUNT;
			if ((py[k] > r) !== (py[j] > r)) xs.push(px[k] + (r - py[k]) * (px[j] - px[k]) / (py[j] - py[k]));
		}
		xs.sort(ascending);
		for (let s = 0; s + 1 < xs.length; s += 2) {
			for (let c = Math.max(0, Math.ceil(xs[s])); c <= Math.min(MOUTH - 1, Math.floor(xs[s + 1])); c++) {
				const i = r * MOUTH + c;
				// (the crop's values are Epic's (v / 255 - 0.5) sqrt 2)
				const R = crop[i] / SQRT2 + 0.5, G = crop[n + i] / SQRT2 + 0.5, B = crop[2 * n + i] / SQRT2 + 0.5;
				const bin = Math.max(0, Math.min(BINS - 1, Math.floor((0.299 * R + 0.587 * G + 0.114 * B) * BINS)));
				const hi = Math.max(R, G, B), lo = Math.min(R, G, B);
				out[1 + bin]++;
				if (hi - lo < 0.25 * hi) out[1 + BINS + bin]++;
			}
		}
	}
	return out;
}

// ---------------------------------------------------------------------------------------------------------------------------
// Epic's smoothing (MetaHumanRealtimeSmoothing.cpp, MetaHumanOneEuroFilter.cpp)

class OneEuro {
	constructor(slope, minCutoff) { this.slope = slope; this.minCutoff = minCutoff; this.deltaCutoff = 1; this.reset(); }
	reset() { this.first = true; this.prev = 0; this.dfirst = true; this.dprev = 0; }
	static alpha(cutoff, dt) { const tau = 1 / (2 * Math.PI * cutoff); return 1 / (1 + tau / dt); }
	filter(raw, dt) {
		const delta = this.first ? 0 : (raw - this.prev) * dt;
		const a = OneEuro.alpha(this.deltaCutoff, dt);
		const est = this.dfirst ? delta : a * delta + (1 - a) * this.dprev;
		this.dfirst = false; this.dprev = est;
		const cutoff = this.minCutoff + this.slope * Math.abs(est);
		const b = OneEuro.alpha(cutoff, dt);
		const out = this.first ? raw : b * raw + (1 - b) * this.prev;
		this.first = false; this.prev = out;
		return out;
	}
}

class Smoothing {
	constructor(T) {
		const n = T.raw_names.length;
		this.frames = new Uint8Array(n).fill(1);
		this.euro = new Array(n).fill(null);
		let max = 1;
		T.raw_names.forEach((name, i) => {
			if (T.one_euro[name]) this.euro[i] = new OneEuro(T.one_euro[name][0], T.one_euro[name][1]);
			else if (T.rolling[name]) { this.frames[i] = T.rolling[name]; max = Math.max(max, T.rolling[name]); }
		});
		this.n = n;
		// the last max frames as they came (before the smoothing), in a ring: newest at ring[newest], count of them kept
		this.max = max; this.ring = Array.from({ length: max }, () => new Float32Array(n)); this.newest = max - 1; this.count = 0;
	}
	reset() { this.count = 0; for (const f of this.euro) if (f) f.reset(); }
	process(frame, dt) {
		const max = this.max, ring = this.ring;
		this.newest = (this.newest + 1) % max;
		ring[this.newest].set(frame);
		if (this.count < max) this.count++;
		for (let i = 0; i < this.n; i++) {
			if (this.euro[i]) { frame[i] = this.euro[i].filter(frame[i], dt); continue; }
			const k = this.frames[i];
			if (k <= 1) continue;
			// (the mean of the newest k frames, newest first)
			const used = Math.min(k, this.count);
			let s = 0;
			for (let j = 0, at = this.newest; j < used; j++, at = at === 0 ? max - 1 : at - 1) s += ring[at][i];
			frame[i] = s / used;
		}
	}
}

/**
 * How far a face is trusted (Docs/CYCLE5.md, Webcam face and arm collision). A close face (the eyes' outer corners CLOSE_PX apart or more)
 * passes as Epic's solver and smoothing give it, unchanged. A smaller one is filtered more as it shrinks (a slower One Euro over Epic's, and
 * a bounded change a frame, so that a frame the solver misreads cannot throw the face to an extreme); under TRUST_PX it fades towards the
 * neutral face, gone at FAR_PX (and as the head network grows unsure), at FADE_PER_S a second, never at once.
 */
const CLOSE_PX = 48, TRUST_PX = 24;
const GATE = { euroSlope: 0.5, euroMinCutoff: 1.5, stepPerS: 6, fadePerS: 3, scoreLo: 0.5, scoreHi: 0.8 };
class FaceGate {
	constructor(n) { this.euro = Array.from({ length: n }, () => new OneEuro(GATE.euroSlope, GATE.euroMinCutoff)); this.prev = new Float32Array(n); this.w = -1; this.k = 0; this.has = false; }
	/** A face found again (the filters start from it); start: a new run (the weight too: the first face is taken at its own) */
	reset(start) { for (const f of this.euro) f.reset(); this.has = false; if (start) this.w = -1; }
	/** frame: the controls after Epic's calibration and smoothing, changed in place; eye: the face's size (px); score: the head network's */
	process(frame, eye, score, dt) {
		const clamp01 = (v) => Math.min(1, Math.max(0, v));
		const k = clamp01((CLOSE_PX - eye) / (CLOSE_PX - FAR_PX));   // (0: a close face, 1: at FAR_PX)
		const target = clamp01((eye - FAR_PX) / (TRUST_PX - FAR_PX)) * clamp01((score - GATE.scoreLo) / (GATE.scoreHi - GATE.scoreLo));
		this.w = this.w < 0 ? target : this.w + Math.min(GATE.fadePerS * dt, Math.max(-GATE.fadePerS * dt, target - this.w));
		this.k = k;
		const step = k > 0 ? GATE.stepPerS * dt / k : Infinity;
		for (let i = 0; i < frame.length; i++) {
			const x = frame[i];
			const y = this.euro[i].filter(x, dt);   // (kept running on a close face too: no jump when it moves back)
			let v = k > 0 ? x + (y - x) * k : x;
			if (this.has && k > 0) v = Math.min(this.prev[i] + step, Math.max(this.prev[i] - step, v));
			this.prev[i] = v;
			frame[i] = this.w < 1 ? v * this.w : v;
		}
		this.has = true;
	}
}

// ---------------------------------------------------------------------------------------------------------------------------

function guiToRaw(T, gui, out) {
	out.fill(0);
	for (const [gi, ri, from, to, slope, cut] of T.mappings) {
		const v = gui[gi], [rs, re] = T.gui_ranges[gi];
		if (from <= v && v < to) out[ri] += slope * v + cut;
		else if (from === rs && v < from) out[ri] += slope * from + cut;
		else if (to === re && v >= to) out[ri] += slope * to + cut;
	}
	for (const [i, v] of T.fixedIdx) out[i] = v;
	return out;
}

const nowMs = () => performance.now();
const absMs = () => performance.timeOrigin + performance.now();   // (the page and the worker have their own time origins: messages carry this clock)

/** A worker's error, to the page */
const postError = (text) => postMessage({ type: 'error', text: String(text) });

/**
 * A worker's camera frames: the newest one not taken yet ({ frame, cap }; a newer one replaces it, the older is closed), put as a picture the
 * page sent or pumped from the camera's stream (Chrome's MediaStreamTrackProcessor, its stream handed over by the page: read at once, so the
 * time read is the arrival)
 */
function frameSlot() {
	let slot = null, wake = null;
	const put = (f) => { if (slot) slot.frame.close(); slot = f; if (wake) { const w = wake; wake = null; w(); } };
	return {
		put,
		async take() { while (!slot) await new Promise((r) => { wake = r; }); const f = slot; slot = null; return f; },
		async pump(readable) {
			const reader = readable.getReader();
			for (;;) {
				const { value, done } = await reader.read();
				if (done) return;
				put({ frame: value, cap: absMs() });
			}
		},
	};
}

// ---------------------------------------------------------------------------------------------------------------------------
// The worker: camera frames -> the three networks -> the solver's GUI controls, posted to the page

function workerMain() {
	let ort = null, S = null, gpu = null, mirror = true, minGap = 1000 / 30, lastT = 0, headEvery = HEAD_EVERY, forceDetect = false;
	let detected = false, points = null, seedBox = null, iw = 0, ih = 0;
	// The body tracker's nose and eyes (the page sends each sample's): where to look for a face too small for the detector (at body distance the
	// eyes are 20 to 30 pixels apart; the detector's picture is 300 pixels wide). Tried and the detector run in turn while no face is tracked
	let bodyHead = null;
	const frames = frameSlot();   // the newest camera frame not solved yet

	async function init(m) {
		const url = (text) => URL.createObjectURL(new Blob([text], { type: 'text/javascript' }));
		ort = await import(url(m.lib));
		ort.env.wasm.numThreads = 1;
		ort.env.wasm.proxy = false;
		ort.env.wasm.wasmBinary = m.wasm;
		ort.env.wasm.wasmPaths = { mjs: url(m.mjs) };
		mirror = m.mirror; minGap = 1000 / m.maxFps; headEvery = m.headEvery; forceDetect = m.forceDetect;
		const t0 = nowMs();
		const onGpu = { executionProviders: ['webgpu'], graphOptimizationLevel: 'all', logSeverityLevel: 3 };
		// the face detector on the CPU: 53 of its nodes (Clip) have no WebGPU kernel, and each one's round trip made it 190 ms on WebGPU against 38 ms on the CPU
		const onCpu = { executionProviders: ['wasm'], graphOptimizationLevel: 'all', logSeverityLevel: 3 };
		S = {
			// (the networks' outputs stay on the GPU: the solver's crop is made there from the head's landmarks; both come back in one read)
			HeadPoseTracker: await ort.InferenceSession.create(new Uint8Array(m.models.HeadPoseTracker), { ...onGpu, preferredOutputLocation: 'gpu-buffer' }),
			GenericRigSolver: await ort.InferenceSession.create(new Uint8Array(m.models.GenericRigSolver), { ...onGpu, preferredOutputLocation: 'gpu-buffer' }),
			FaceDetector: await ort.InferenceSession.create(new Uint8Array(m.models.FaceDetector), onCpu),
		};
		// onnxruntime's own GPU device: the crops are written into buffers the networks read where they are (no upload, no read of the picture)
		let device = ort.env.webgpu.device;
		if (device && typeof device.then === 'function') device = await device;
		if (!device || typeof device.createComputePipeline !== 'function') throw new Error('onnxruntime gave no WebGPU device');
		const made = nowMs() - t0;
		gpu = gpuSteps(device);
		// the first run of each compiles its shaders: done before the face shows (the crops' buffers start at 0)
		const h = await S.HeadPoseTracker.run({ input: gpu.input('head') });
		for (const t of Object.values(h)) t.dispose();
		for (const t of Object.values(await S.GenericRigSolver.run({ input: gpu.input('solver') }))) t.dispose();
		await S.FaceDetector.run({ input: new ort.Tensor('float32', new Float32Array(3 * DETECTOR * DETECTOR), [1, 3, DETECTOR, DETECTOR]) });
		postMessage({ type: 'log', text: `networks made in ${made.toFixed(0)} ms, first runs (shader compile) ${(nowMs() - t0 - made).toFixed(0)} ms` });
	}

	/** The GPU steps on onnxruntime's device: the camera frame as a texture, the crops (WARP_WGSL) into the networks' input buffers, and reads */
	function gpuSteps(device) {
		const U = GPUBufferUsage;
		const module = device.createShaderModule({ code: WARP_WGSL });
		const pipeline = device.createComputePipeline({ layout: 'auto', compute: { module, entryPoint: 'main' } });
		const layout = pipeline.getBindGroupLayout(0);
		const sizes = { det: [DETECTOR, DETECTOR], head: [HEAD, HEAD], solver: [SOLVER_W, SOLVER_H], mouth: [MOUTH, MOUTH] };
		// per crop: its buffer, its uniform, its bind group (made again only when the frame's texture or the landmarks' buffer is another) and the
		// network's input tensor
		const out = {}, params = {}, binds = {}, inputs = {};
		for (const [k, [w, h]] of Object.entries(sizes)) {
			out[k] = device.createBuffer({ size: 3 * w * h * 4, usage: U.STORAGE | U.COPY_SRC | U.COPY_DST });
			params[k] = device.createBuffer({ size: 64, usage: U.UNIFORM | U.COPY_DST });
		}
		const none = device.createBuffer({ size: 16, usage: U.STORAGE });
		// (a crop's uniform is written here, then copied by writeBuffer at the call: one for every crop)
		const uniform = new ArrayBuffer(64), uniformF = new Float32Array(uniform), uniformU = new Uint32Array(uniform);
		// (the read-back buffers by size, unmapped and used again)
		const staging = new Map();
		let tex = null, view = null, texW = 0, texH = 0;
		return {
			out, sizes,
			/** The camera frame (a VideoFrame or an ImageBitmap) into the texture; its size */
			upload(frame) {
				const w = frame.displayWidth || frame.width, h = frame.displayHeight || frame.height;
				if (!tex || texW !== w || texH !== h) {
					if (tex) tex.destroy();
					tex = device.createTexture({ size: [w, h], format: 'rgba8unorm', usage: GPUTextureUsage.TEXTURE_BINDING | GPUTextureUsage.COPY_DST | GPUTextureUsage.RENDER_ATTACHMENT });
					view = tex.createView(); texW = w; texH = h;
				}
				device.queue.copyExternalImageToTexture({ source: frame }, { texture: tex }, [w, h]);
				return [w, h];
			},
			/** One crop into a network's input (kind det, head or solver); m: the crop's map, or with lm (the head network's landmarks buffer) the head crop's map */
			warp(kind, m, lm) {
				const [tw, th] = sizes[kind];
				for (let i = 0; i < 6; i++) uniformF[i] = m[i];
				uniformU[8] = tw; uniformU[9] = th; uniformU[10] = texW; uniformU[11] = texH;
				uniformU[12] = kind === 'det' ? 1 : 0; uniformU[13] = mirror ? 1 : 0; uniformU[14] = lm ? 1 : 0;
				device.queue.writeBuffer(params[kind], 0, uniform);
				const src = lm || none;
				let bind = binds[kind];
				if (!bind || bind.view !== view || bind.src !== src) {
					bind = binds[kind] = { view, src, group: device.createBindGroup({ layout, entries: [
						{ binding: 0, resource: view }, { binding: 1, resource: { buffer: out[kind] } }, { binding: 2, resource: { buffer: params[kind] } }, { binding: 3, resource: { buffer: src } }] }) };
				}
				const enc = device.createCommandEncoder();
				const pass = enc.beginComputePass();
				pass.setPipeline(pipeline); pass.setBindGroup(0, bind.group); pass.dispatchWorkgroups(Math.ceil(tw / 16), Math.ceil(th / 16)); pass.end();
				device.queue.submit([enc.finish()]);
			},
			/** A network's input: the crop's buffer as a tensor */
			input(kind) {
				if (!inputs[kind]) { const [w, h] = sizes[kind]; inputs[kind] = ort.Tensor.fromGpuBuffer(out[kind], { dataType: 'float32', dims: [1, 3, h, w] }); }
				return inputs[kind];
			},
			/** Reads buffers back ([GPUBuffer, bytes] ...): a promise of one Float32Array each (asked for now, so it resolves as soon as the GPU has done the work before it) */
			read(list) {
				const total = list.reduce((s, [, n]) => s + n, 0);
				if (!staging.has(total)) staging.set(total, []);
				const free = staging.get(total);
				const buffer = free.pop() || device.createBuffer({ size: total, usage: U.MAP_READ | U.COPY_DST });
				const enc = device.createCommandEncoder();
				let at = 0;
				for (const [b, n] of list) { enc.copyBufferToBuffer(b, 0, buffer, at, n); at += n; }
				device.queue.submit([enc.finish()]);
				return buffer.mapAsync(GPUMapMode.READ).then(() => {
					const all = new Float32Array(buffer.getMappedRange().slice(0));
					buffer.unmap();
					free.push(buffer);
					let o = 0;
					return list.map(([, n]) => { const v = all.subarray(o / 4, (o + n) / 4); o += n; return v; });
				});
			},
		};
	}

	const bytesOf = (t) => t.dims.reduce((a, b) => a * b, 1) * 4;

	/** The face detector on the whole frame (only while no face is tracked): the head crop of its best face, or null */
	async function detect(timing) {
		const t = nowMs();
		gpu.warp('det', bboxTransform([0, 0, 1, 1], iw, ih, DETECTOR, 'detector'));
		const [pixels] = await gpu.read([[gpu.out.det, 3 * DETECTOR * DETECTOR * 4]]);
		const o = await S.FaceDetector.run({ input: new ort.Tensor('float32', Float32Array.from(pixels), [1, 3, DETECTOR, DETECTOR]) });
		const faces = hardNms(o.output.data, o['865'].data, o.output.dims[1], 0.45, 0.3);
		timing.det = nowMs() - t;
		if (!faces.length) return null;
		// (several faces: the most prominent, the largest of those the detector is sure of; Epic's node takes the surest)
		const sure = faces.filter((x) => x.s >= 0.5);
		const f = (sure.length ? sure : faces).reduce((a, b) => (b.area > a.area ? b : a));
		f.y1 -= 0.33 * (f.y2 - f.y1);   // the forehead: the box of the dense landmarks
		return bboxTransform([f.x1, f.y1, f.x2, f.y2], iw, ih, HEAD, 'sparse');
	}

	/**
	 * The two networks on the frame in the texture, from the head crop mHead: the solver's crop is made on the GPU from the head network's
	 * landmarks, and the controls, landmarks and score come back in one read: returned as a promise, not waited for here, so the next
	 * frame can be sent while this one is still queued behind the game's frames (the GPU is shared with them). Only the loop calls it, one
	 * frame after the other (onnxruntime's runs must not overlap, and the frame texture and the crops' buffers are used in queue order).
	 */
	async function submit(mHead, timing, runHead, mMouth) {
		let t = nowMs();
		if (runHead) {
			gpu.warp('head', mHead);
			const h = await S.HeadPoseTracker.run({ input: gpu.input('head') }, ['landmarks', 'score']);   // (the head's rotation and joints are not used: face only)
			dropHead();   // (the work that reads the older outputs is queued already: they can go back to onnxruntime)
			lastHead = { lm: h.landmarks, score: h.score, mHead };
		}
		timing.head = nowMs() - t;
		t = nowMs();
		const H = lastHead;
		let s = null, back;
		try {
			gpu.warp('solver', H.mHead, H.lm.gpuBuffer);
			s = await S.GenericRigSolver.run({ input: gpu.input('solver') });
			const list = [[s.controls.gpuBuffer, bytesOf(s.controls)]];
			if (runHead) list.push([H.lm.gpuBuffer, bytesOf(H.lm)], [H.score.gpuBuffer, 4]);
			// (the mouth's picture for the tongue check, on the head network's frames: cut where the lips were, measured against this frame's lip line)
			if (runHead && mMouth) { gpu.warp('mouth', mMouth); list.push([gpu.out.mouth, 3 * MOUTH * MOUTH * 4]); }
			back = gpu.read(list);
		} finally {
			if (s) s.controls.dispose();
		}
		timing.solve = nowMs() - t;
		// (wrapped: an async function would wait for a promise it returns)
		return { result: back.then(([controls, lm, sc, mouth]) => ({ controls, lm: lm || null, score: sc ? sc[0] : null, mHead: H.mHead, mouth: mouth || null, mMouth })) };
	}

	/** The newest head network outputs (on the GPU, with the head crop they came from): the frames that skip the head network crop the solver from them */
	let lastHead = null, sinceHead = 0;
	function dropHead() { if (lastHead) { lastHead.lm.dispose(); lastHead.score.dispose(); lastHead = null; } }
	/** The picture flipped or not. The tracked face is where the flipped landmarks are, so the next head crop starts from their box: the face detector does not run again */
	function setMirror(on) {
		if (on === mirror) return;
		mirror = on;
		gen++;   // (frames in flight were read unflipped: their results are dropped)
		dropHead();
		if (detected && points && iw) {
			let x1 = Infinity, x2 = -Infinity, y1 = Infinity, y2 = -Infinity;
			for (let i = 0; i < points.length; i += 2) { const x = iw - points[i], y = points[i + 1]; if (x < x1) x1 = x; if (x > x2) x2 = x; if (y < y1) y1 = y; if (y > y2) y2 = y; }
			seedBox = [x1 / iw, y1 / ih, x2 / iw, y2 / ih];
			detected = false;
		}
	}

	/** The body tracker's eyes in the camera's picture (pixels, as the face's network sees it), when it saw them in the last 200 ms: { cx, cy, e } (their middle, their distance), or null */
	function bodyEyes() {
		if (!bodyHead || absMs() - bodyHead.at > 200 || !iw) return null;
		const p = bodyHead.pts;   // the nose, the left eye's outer corner, the right eye's: x, y (0 to 1 of the camera's picture), visibility
		for (let k = 0; k < 9; k += 3) if (!(p[k + 2] > 0.5 && p[k] >= 0 && p[k] <= 1 && p[k + 1] >= 0 && p[k + 1] <= 1)) return null;
		const X = (k) => (mirror ? 1 - p[k] : p[k]) * iw, Y = (k) => p[k + 1] * ih;
		const e = Math.hypot(X(3) - X(6), Y(3) - Y(6));
		return e < 6 ? null : { cx: (X(3) + X(6)) / 2, cy: (Y(3) + Y(6)) / 2, e };
	}
	/** The head crop around the body tracker's eyes (the box of the head network's landmarks, measured on near and far faces: 1.6 eye distances wide, 2.2 high, centred 0.3 below the eyes), or null */
	function bodySeed() {
		const b = bodyEyes();
		if (!b) return null;
		const { e } = b, cx = b.cx, cy = b.cy + 0.3 * e;
		return bboxTransform([(cx - 0.8 * e) / iw, (cy - 1.1 * e) / ih, (cx + 0.8 * e) / iw, (cy + 1.1 * e) / ih], iw, ih, HEAD, 'sparse');
	}
	/**
	 * One person (Docs/CYCLE5.md, Webcam face and arm collision): while the body tracker sees a head, the face is that head's. A tracked face
	 * whose eyes lie more than an eye distance and a half from the body's eyes is another person's: it is let go, and the next frame looks
	 * where the body's eyes are (the detector, which would find any face, is not asked while the body sees one)
	 */
	function samePerson(pts) {
		const b = bodyEyes();
		if (!b) return true;
		const cx = (pts[EYE_A * 2] + pts[EYE_B * 2]) / 2, cy = (pts[EYE_A * 2 + 1] + pts[EYE_B * 2 + 1]) / 2;
		const e = Math.max(b.e, Math.hypot(pts[EYE_A * 2] - pts[EYE_B * 2], pts[EYE_A * 2 + 1] - pts[EYE_B * 2 + 1]));
		return Math.hypot(cx - b.cx, cy - b.cy) <= 1.5 * e;
	}
	let otherPerson = 0;   // (faces let go as another person's: the trace's count)

	let inFlight = 0, gen = 0, freed = null, lastScore = 0, lastFar = false, lastEye = 0;
	const release = () => { inFlight--; if (freed) { const f = freed; freed = null; f(); } };

	/** A frame's result: the landmarks become the next head crop's; a lost face sends the next frame to the detector and drops the frames still in flight */
	function settle(g, res, f, start, timing) {
		if (g !== gen) return;
		const done = absMs();
		timing.total = done - start;
		if (res && res.score === null) {
			// a frame that skipped the head network: the face is where the last head run found it
			const msg = { type: 'frame', cap: f.cap, start, done, timing, score: lastScore, lost: false, far: lastFar, eye: lastEye, gui: Float32Array.from(res.controls) };
			postMessage(msg, [msg.gui.buffer]);
			return;
		}
		const msg = { type: 'frame', cap: f.cap, start, done, timing, score: res ? res.score : 0, lost: true, far: false };
		if (res && res.score > 0.5) {
			const { lm, mHead } = res, n = lm.length / 2;
			// (the landmarks in the image, written over the last frame's: they are read only before the next result)
			if (!points || points.length !== lm.length) points = new Float32Array(lm.length);
			const pts = points;
			for (let i = 0; i < n; i++) {
				const px = (lm[i * 2] + 0.5) * HEAD, py = (lm[i * 2 + 1] + 0.5) * HEAD;
				pts[i * 2] = mHead[0] * px + mHead[1] * py + mHead[2]; pts[i * 2 + 1] = mHead[3] * px + mHead[4] * py + mHead[5];
			}
			if (!samePerson(pts)) {
				// (another person's face: let go; the frames in flight were cropped from it)
				otherPerson++;
				detected = false; gen++; dropHead();
				postMessage({ ...msg, other: otherPerson });
				return;
			}
			detected = true;
			const dx = pts[EYE_A * 2] - pts[EYE_B * 2], dy = pts[EYE_A * 2 + 1] - pts[EYE_B * 2 + 1];
			msg.eye = lastEye = Math.hypot(dx, dy);   // (the eyes' outer corners apart in pixels: the face's size)
			msg.far = lastFar = lastEye < FAR_PX;
			lastScore = res.score;
			if (forceDetect) detected = false;   // (a test: the detector on every frame)
			msg.lost = false;
			msg.gui = Float32Array.from(res.controls);
			if (res.mouth) msg.mouth = mouthStats(res.mouth, res.mMouth, pts);
			postMessage(msg, msg.mouth ? [msg.gui.buffer, msg.mouth.buffer] : [msg.gui.buffer]);
			return;
		}
		if (res) { detected = false; gen++; dropHead(); }
		postMessage(msg);
	}

	async function loop() {
		for (;;) {
			// (no face tracked and frames in flight: their results say where the face is, or send the next frame to the detector)
			while (inFlight >= MAX_IN_FLIGHT || (inFlight > 0 && !detected && !seedBox)) await new Promise((r) => { freed = r; });
			const f = await frames.take();
			const start = absMs();
			if (start - lastT < minGap * 0.8) { f.frame.close(); continue; }
			lastT = start;
			const timing = { grab: 0, det: 0, head: 0, solve: 0, total: 0 };
			const t = nowMs();
			try { [iw, ih] = gpu.upload(f.frame); } finally { f.frame.close(); }   // (the copy is taken at the call: the frame goes back to the camera at once)
			let mHead, mMouth = null;
			// the head crop from the newest landmarks back from the GPU (Epic's tracker takes the last frame's; here up to MAX_IN_FLIGHT frames back)
			const tracked = detected;
			if (detected) { mHead = pointsTransform(points, HEAD, HEAD); mMouth = mouthMap(points); }
			else if (seedBox) { mHead = bboxTransform(seedBox, iw, ih, HEAD, 'sparse'); seedBox = null; }
			else if (!(mHead = bodySeed())) {   // (the body sees a head: the face is looked for there only, one person)
				if (!(mHead = await detect(timing))) { timing.total = absMs() - start; postMessage({ type: 'frame', cap: f.cap, start, done: absMs(), timing, score: 0, lost: true, far: false }); continue; }
			}
			timing.grab = nowMs() - t;
			const g = gen;
			let back;
			// the head network on every headEvery-th frame of a tracked face (and always on a face just found); the others crop the solver from its last landmarks
			const runHead = !tracked || !lastHead || ++sinceHead >= headEvery;
			if (runHead) sinceHead = 0;
			try { back = await submit(mHead, timing, runHead, mMouth); } catch (x) { postError('solve: ' + why(x)); return; }
			inFlight++;
			back.result.then((res) => settle(g, res, f, start, timing), (x) => postError('solve: ' + why(x))).finally(release);
		}
	}

	self.onmessage = (e) => {
		const m = e.data;
		if (m.type === 'init') init(m).then(() => { postMessage({ type: 'ready' }); loop().catch((x) => postError('solve: ' + why(x))); }, (x) => postError('init: ' + why(x)));
		else if (m.type === 'frames') frames.pump(m.readable).catch((x) => postError('frames: ' + x));
		else if (m.type === 'bitmap') frames.put({ frame: m.bitmap, cap: m.cap });
		else if (m.type === 'mirror') setMirror(!!m.on);
		else if (m.type === 'fps') minGap = 1000 / m.fps;
		else if (m.type === 'head') bodyHead = { pts: m.pts, at: absMs() };
		else if (m.type === 'crop') { const k = m.kind || 'solver', [w, h] = gpu.sizes[k]; gpu.read([[gpu.out[k], 3 * w * h * 4]]).then(([v]) => postMessage({ type: 'crop', data: Float32Array.from(v) })); }   // (a test: the last input of the solver, or the mouth's picture)
	};
}

// ---------------------------------------------------------------------------------------------------------------------------
// The body workers (beside the face's, Docs/MOCAP_ROUND.md): Google's MediaPipe Pose Landmarker and Hand Landmarker (@mediapipe/tasks-vision,
// Apache-2.0) on the CPU (their XNNPACK wasm: no GPU time taken from the game), two workers working in step on their own copy of the
// camera's frames:
//  - the pose worker: the body's 33 points (metric, hip-centred, with their visibility) and their place in the picture; from its wrist,
//    index and pinky points a square around each hand, both cut out of the same frame into one 512 x 256 picture (the left hand on the
//    left), sent straight to the hand worker. A hand is about 20 pixels in a whole-body picture: the hand model needs it this close.
//  - the hand worker: each hand's 21 points (metric, the hand's own centre; their axes the camera's, the crops are not turned) and their
//    place in the frame.
// The page joins the two by the frame's number and writes them for the game, which turns them into the skeleton's rotations
// (MwhLiveMocap.cpp). Holistic Landmarker (the same models with a face mesh, one task) took 57 ms a frame on the CPU: 17 fps.

const BODY_POINTS = 33, HAND_POINTS = 21, HAND_CROP = 256;

/** The square cut around each hand (pixels of the frame: [x, y, size] or null), from the body's points in the picture (0 to 1) */
function handBoxes(image, w, h) {
	const P = (i) => [image[i * 4] * w, image[i * 4 + 1] * h];
	return [[15, 17, 19], [16, 18, 20]].map(([wi, pi, ii]) => {
		// (a wrist outside the picture has no hand to cut out: a fingertip at the edge would be taken for a hand)
		const wx = image[wi * 4], wy = image[wi * 4 + 1];
		if (image[wi * 4 + 3] < 0.3 || wx < 0 || wx > 1 || wy < 0 || wy > 1) return null;
		const W = P(wi), K = [(P(pi)[0] + P(ii)[0]) / 2, (P(pi)[1] + P(ii)[1]) / 2];
		const d = Math.hypot(K[0] - W[0], K[1] - W[1]);
		// (the body's index and pinky points lie about the knuckles, under half the hand's length from the wrist: the square, centred a little past
		// them, holds the open hand whichever way it points, and the wrist)
		const size = Math.min(Math.max(5.5 * d, 64), 0.7 * h), cx = W[0] + 1.2 * (K[0] - W[0]), cy = W[1] + 1.2 * (K[1] - W[1]);
		return [cx - size / 2, cy - size / 2, size];
	});
}

function bodyWorkerMain(role) {
	let task = null, minGap = 1000 / 30, lastT = 0, lastTs = 0, seq = 0, handBusy = false, canvas = null, ctx = null, wantCrop = false;
	let port = null;   // (the channel between the pose worker and the hand worker)
	const frames = frameSlot();   // (the pose worker's: the newest camera frame not tracked yet)
	const stamp = () => (lastTs = Math.max(lastTs + 1, Math.round(nowMs())));   // (the tasks want rising whole milliseconds)
	async function init(m) {
		const url = (data, type) => URL.createObjectURL(new Blob([data], { type }));
		const vision = await import(url(m.lib, 'text/javascript'));
		// (in a module worker the library's loader is imported as a module: its importScripts throws, and it falls back to import())
		const files = { wasmLoaderPath: url(m.loader, 'text/javascript'), wasmBinaryPath: url(m.wasm, 'application/wasm') };
		const base = { baseOptions: { modelAssetBuffer: new Uint8Array(m.model), delegate: 'CPU' }, runningMode: 'VIDEO' };
		minGap = 1000 / m.maxFps;
		const t0 = nowMs();
		port = m.handPort;
		if (role === 'pose') {
			task = await vision.PoseLandmarker.createFromOptions(files, { ...base, numPoses: 1, outputSegmentationMasks: false });
			port.onmessage = () => { handBusy = false; };   // (the hand worker is free: a new picture is sent only then, so none waits in a queue)
			canvas = new OffscreenCanvas(2 * HAND_CROP, HAND_CROP);
			ctx = canvas.getContext('2d', { alpha: false });
		} else {
			task = await vision.HandLandmarker.createFromOptions(files, { ...base, numHands: 2 });
			port.onmessage = (e) => hands(e.data);
		}
		postMessage({ type: 'log', text: `${role} tracker made in ${(nowMs() - t0).toFixed(0)} ms` });
	}
	const copyPoints = (list, n, out, at, stride) => {
		for (let i = 0; i < n; i++) {
			const p = list[i], o = at + i * stride;
			out[o] = p.x; out[o + 1] = p.y; out[o + 2] = p.z;
			if (stride > 3) out[o + 3] = p.visibility ?? 1;
		}
	};
	/** The pose worker's frame: the body's points, then the hands' picture to the hand worker */
	async function loop() {
		for (;;) {
			const f = await frames.take();
			const start = absMs();
			if (start - lastT < minGap * 0.8) { f.frame.close(); continue; }
			lastT = start;
			const n = ++seq;
			const w = f.frame.displayWidth || f.frame.width, h = f.frame.displayHeight || f.frame.height;
			const t = nowMs();
			let res, boxes = null;
			try {
				res = task.detectForVideo(f.frame, stamp());
				const pose = res.landmarks && res.landmarks[0], world = res.worldLandmarks && res.worldLandmarks[0];
				if (pose && world && pose.length >= BODY_POINTS && world.length >= BODY_POINTS) {
					res = { world: new Float32Array(BODY_POINTS * 4), image: new Float32Array(BODY_POINTS * 4) };
					copyPoints(world, BODY_POINTS, res.world, 0, 4);
					copyPoints(pose, BODY_POINTS, res.image, 0, 4);
					boxes = handBoxes(res.image, w, h);
					if ((boxes[0] || boxes[1]) && !handBusy) {
						ctx.fillStyle = '#000'; ctx.fillRect(0, 0, 2 * HAND_CROP, HAND_CROP);
						boxes.forEach((b, side) => { if (b) ctx.drawImage(f.frame, b[0], b[1], b[2], b[2], side * HAND_CROP, 0, HAND_CROP, HAND_CROP); });
						if (wantCrop) { wantCrop = false; createImageBitmap(canvas).then((c) => postMessage({ type: 'crop', bitmap: c }, [c])); }   // (a test: the hands' picture)
						const bitmap = canvas.transferToImageBitmap();
						handBusy = true;
						port.postMessage({ seq: n, cap: f.cap, bitmap, boxes, w, h }, [bitmap]);
					} else boxes = null;
				} else res = null;
			} catch (x) { f.frame.close(); postError('body: ' + why(x)); return; }
			f.frame.close();
			const msg = { type: 'body', seq: n, cap: f.cap, start, done: absMs(), ms: nowMs() - t, found: !!res, hands: !!boxes, aspect: w / h };
			if (res) postMessage({ ...msg, ...res }, [res.world.buffer, res.image.buffer]); else postMessage(msg);
		}
	}
	/** The hand worker's picture: both hands, back in the frame's terms */
	function hands(m) {
		const t = nowMs();
		const out = { world: new Float32Array(2 * HAND_POINTS * 3), image: new Float32Array(2 * HAND_POINTS * 3), ok: [0, 0] };
		try {
			const res = task.detectForVideo(m.bitmap, stamp());
			(res.landmarks || []).forEach((l, i) => {
				// (which half of the picture its wrist is in says which hand it is; the model's own left or right is a guess from its shape)
				const side = l[0].x < 0.5 ? 0 : 1, b = m.boxes[side];
				if (!b || out.ok[side] || !res.worldLandmarks[i]) return;
				out.ok[side] = 1;
				copyPoints(res.worldLandmarks[i], HAND_POINTS, out.world, side * HAND_POINTS * 3, 3);
				for (let k = 0; k < HAND_POINTS; k++) {
					const o = (side * HAND_POINTS + k) * 3;
					out.image[o] = (b[0] + (l[k].x * 2 - side) * b[2]) / m.w;
					out.image[o + 1] = (b[1] + l[k].y * b[2]) / m.h;
					out.image[o + 2] = l[k].z;
				}
			});
		} catch (x) { postError('hands: ' + why(x)); }
		m.bitmap.close();
		postMessage({ type: 'hands', seq: m.seq, ms: nowMs() - t, ...out }, [out.world.buffer, out.image.buffer]);
		port.postMessage(0);
	}
	self.onmessage = (e) => {
		const m = e.data;
		if (m.type === 'init') init(m).then(() => { postMessage({ type: 'ready' }); if (role === 'pose') loop().catch((x) => postError('body: ' + why(x))); }, (x) => postError('init: ' + why(x)));
		else if (m.type === 'frames') frames.pump(m.readable).catch((x) => postError('frames: ' + x));
		else if (m.type === 'bitmap') frames.put({ frame: m.bitmap, cap: m.cap });
		else if (m.type === 'fps') minGap = 1000 / m.fps;
		else if (m.type === 'crop') wantCrop = true;
	};
}

if (typeof WorkerGlobalScope !== 'undefined' && self instanceof WorkerGlobalScope) {
	if (self.name === 'mwh-webcam-pose') bodyWorkerMain('pose');
	else if (self.name === 'mwh-webcam-hands') bodyWorkerMain('hands');
	else workerMain();
}

// ---------------------------------------------------------------------------------------------------------------------------
// Tongue out (ours: Epic's solver gives no tongue; Docs/CYCLE4.md, Face details). The head network draws its outer lip line around a
// tongue that is out, as if the lips were that large; around an open mouth it draws the line about the dark of the mouth and the teeth.
// So the lip-coloured area inside the line (the dark and the pale bright pixels left out), over the eyes' distance squared, is measured
// against the neutral face's (the frames of Epic's neutral calibration): about 1 at rest and when speaking, 2 and more with the tongue
// out, and also with the mouth wide open (the tongue lying inside it), which the dark of the open mouth tells apart: over TONGUE.maxDark
// of the area dark, no tongue. It counts once it holds for TONGUE.hold measurements (the head network's frames: 15 a second); the
// control eases in and out (TONGUE.tau seconds). A face smaller than TONGUE.minEye (the eyes' outer corners apart, pixels) has none.
const TONGUE = { lo: 1.8, hi: 2.3, maxDark: 0.15, hold: 3, minEye: 40, tau: 0.08 };
class Tongue {
	constructor() { this.reset(); }
	reset() { this.cal = []; this.ylip = 0; this.mass0 = 0; this.up = 0; this.on = false; this.value = 0; this.rel = 0; this.raw = 0; this.dark = 0; }
	/** One measurement (mouthStats): the lip-coloured area (the dark of an open mouth and the pale bright teeth left out, by the neutral lips' luminance) and the dark share */
	measure(s) {
		let all = 0, dark = 0, pale = 0;
		for (let b = 0; b < BINS; b++) {
			const y = (b + 0.5) / BINS, n = s[1 + b];
			all += n;
			if (y < 0.5 * this.ylip) dark += n;
			else if (y > 1.1 * this.ylip) pale += s[1 + BINS + b];
		}
		return all ? { mass: s[0] * (1 - (dark + pale) / all), dark: dark / all } : { mass: 0, dark: 1 };
	}
	/** The neutral face's numbers from the calibration frames' measurements: the lips' median luminance, then their area */
	finish() {
		const cal = this.cal;
		this.cal = [];
		if (cal.length < 3) { this.mass0 = 0; return; }
		const h = new Float64Array(BINS);
		for (const s of cal) for (let b = 0; b < BINS; b++) h[b] += s[1 + b];
		const total = h.reduce((a, v) => a + v, 0);
		let acc = 0, b = 0;
		for (; b < BINS - 1 && acc + h[b] < total / 2; b++) acc += h[b];
		this.ylip = (b + 0.5) / BINS;
		const m = cal.map((s) => this.measure(s).mass).sort((x, y) => x - y);
		this.mass0 = m[m.length >> 1];
	}
	/** A solved frame: its measurement (null on the frames without the head network), the face's size, the seconds since the last frame; the control's value */
	update(s, eye, dt) {
		if (s && this.mass0 > 0) {
			const { mass, dark } = this.measure(s);
			this.rel = mass / this.mass0; this.dark = dark;
			this.raw = eye >= TONGUE.minEye && dark <= TONGUE.maxDark ? Math.min(1, Math.max(0, (this.rel - TONGUE.lo) / (TONGUE.hi - TONGUE.lo))) : 0;
			this.up = this.raw >= 0.5 ? this.up + 1 : 0;
			if (this.up >= TONGUE.hold) this.on = true;
			else if (this.raw < 0.25) this.on = false;
		}
		this.value += ((this.on ? this.raw : 0) - this.value) * Math.min(1, dt / TONGUE.tau);
		return this.value;
	}
}

// ---------------------------------------------------------------------------------------------------------------------------
// The page: the camera, the files, the worker, and what the game reads (calibration, smoothing, the shared memory)

export function create(host) {
	const q = new URLSearchParams(typeof location !== 'undefined' ? location.search : '');
	const trace = host.trace || q.get('mwhcam_trace') === '1';
	const say = (...a) => { try { console.log('WEBCAM', ...a); } catch (e) { /* no console */ } };
	// the game's memory views, asked for again only when a growth of the memory detached them (a shared memory's old views stay valid)
	let views = null, dv = null;
	const mem = () => {
		if (!views || !views.i32.length) { views = host.mem(); dv = new DataView(views.u8.buffer); }
		return views;
	};
	const box = host.box;   // a byte address, a multiple of 16
	const word = (i) => box / 4 + i;
	const put = (i, v) => { mem().i32[word(i)] = v; };
	const putF = (i, v) => { mem().f32[word(i)] = v; };
	const putF64 = (i, v) => { mem(); dv.setFloat64(4 * word(i), v, true); };
	let curState = STATE.Off;
	const setState = (s, err) => { curState = s; if (err !== undefined) put(WORDS.error, err); Atomics.store(mem().i32, word(WORDS.state), s); updatePreview(); faceRate(); };
	// With the body tracked and the face too small to solve (the visitor stands back for the body), the face's networks look 5 times a second
	// instead of at the camera's rate: the GPU time goes to the game, and a face that comes closer is found within 0.2 s
	let faceSlow = false;
	function faceRate() {
		// (a face solved too small only: a face lost after it was seen small is looked for at the full rate, to be found again at once)
		const slow = curState === STATE.TooFar && !lostSince && bodyOn && !!body;
		if (slow === faceSlow || !worker) return;
		faceSlow = slow;
		worker.postMessage({ type: 'fps', fps: slow ? 5 : host.maxFps || 30 });
	}

	let T = null, stream = null, video = null, worker = null, running = false, runId = 0;
	let mirror = host.mirror !== false;
	let neutral = null, calibrating = 0, calibSum = null, calibN = 0, calibTarget = 0, calibStart = 0;
	let lostSince = 0, last = null, smoothing = null, frameNo = 0, lastT = 0, lastFrameAt = 0, watchdog = 0;
	let seenEye = 0;   // the size of the last face found (the eyes' outer corners apart, pixels; 0: none yet)
	let browBoost = 1, browIdx = null;   // the Brow boost (setBrowBoost) and the indices of the controls it scales
	let abort = null, hiddenTimer = 0, preview = host.preview !== false, pv = null, cancelWait = null;
	// the controls of a frame: as solved, held for a lost face, as shown (the last shown is `last`); the files' sizes (webcam_assets.json)
	let raw = null, hold = null, shown = null, calIdx = null, cropWait = null, selfText = null, assetSizes = {};
	const tongue = new Tongue();
	let tongueIdx = -1;   // CTRL_expressions_tongueOut among the raw controls
	let gate = null, otherFaces = 0, nonFinite = 0;   // how far the face is trusted (FaceGate); faces let go as another person's (the worker's count); solver values that were no number
	const gateOn = q.get('mwhcam_gate') !== '0';   // (?mwhcam_gate=0, a test: the face as the solver and Epic's smoothing give it, at any size)
	// (the trace's controls before the gate: the jaw, the blinks, the brows' inner raise; their indices once the tables are read)
	const PRE_NAMES = ['CTRL_expressions_jawOpen', 'CTRL_expressions_eyeBlinkL', 'CTRL_expressions_eyeBlinkR', 'CTRL_expressions_browRaiseInL'];
	let preIdx = [];
	const pre = new Float32Array(PRE_NAMES.length);
	// a test (?mwhcam_stress=1): random GUI controls inside their ranges, each set held half a second, in place of the solver's (the whole
	// chain after the solver and the rig see every combination the face board allows)
	const stress = q.get('mwhcam_stress') === '1' ? {
		until: 0, vec: null, n: 0,
		next(gui, t) {
			if (!this.vec || t >= this.until) {
				this.vec = Float32Array.from(T.gui_ranges, ([lo, hi]) => lo + Math.random() * (hi - lo));
				this.until = t + 500; this.n++;
				say('STRESS', this.n);
			}
			gui.set(this.vec);
		},
	} : null;
	const fpsWindow = [];   // (the last 30 solved frames' times)
	const windowFps = (now) => (fpsWindow.length > 1 ? 1000 * (fpsWindow.length - 1) / (now - fpsWindow[0]) : 0);

	// ---- The body (setBody): the pose and hand workers, their files fetched once a visit when the camera starts
	let bodyOn = host.body !== false, bodyRun = 0, body = null, bodyFiles = null;   // (the body and hands go with the face: one mode; off only for a test)
	const bw = (i) => word(BODY_WORD + i);
	const bodySay = (state, error) => { if (error !== undefined) mem().i32[bw(BW.error)] = error; Atomics.store(mem().i32, bw(BW.state), state); };

	/** The body's files (the percent in its own word), then the two workers with their trackers made, then the camera's frames to the pose worker */
	async function startBody(id) {
		if (body || !running || id !== runId || !selfText) return;
		const run = ++bodyRun;
		const b = body = { workers: [], track: null, fps: [], frames: 0, lastSeen: 0, handsAt: 0, abort: new AbortController() };
		const alive = () => { if (body !== b || run !== bodyRun) throw STOPPED; };
		bodySay(BODY_STATE.Loading, ERROR.None);
		mem().i32[bw(BW.percent)] = 0;
		try {
			const names = ['mp/vision_bundle.mjs', 'mp/vision_wasm_module_internal.js', 'mp/vision_wasm_module_internal.wasm', 'mp/pose_landmarker_full.task', 'mp/hand_landmarker.task'];
			// (fetched once for the page's life: kept in this page's memory, never stored, and handed to new workers as copies)
			const sizes = assetSizes;   // (read by loadAssets, which ran first)
			const total = names.reduce((s, n) => s + (sizes[n] || 0), 0) || 1;
			const done = {};
			const got = bodyFiles || await Promise.all(names.map(async (n, i) => {
				const r = await fetch(host.base + n, { signal: b.abort.signal, cache: 'no-store' });
				if (!r.ok) throw new Error(n + ' ' + r.status);
				if (i < 2) return r.text();
				const reader = r.body.getReader(), chunks = [];
				let at = 0;
				for (;;) {
					const { done: end, value } = await reader.read();
					if (end) break;
					chunks.push(value); at += value.length; done[n] = at;
					mem().i32[bw(BW.percent)] = Math.min(99, Math.round(100 * Object.values(done).reduce((x, y) => x + y, 0) / total));
				}
				const out = new Uint8Array(at);
				let o = 0;
				for (const c of chunks) { out.set(c, o); o += c.length; }
				return out.buffer;
			}));
			alive();
			bodyFiles = got;
			const [lib, loader, wasm, poseModel, handModel] = got;
			const channel = new MessageChannel();
			const make = (name, model, port) => new Promise((resolve, reject) => {
				const url = URL.createObjectURL(new Blob([selfText], { type: 'text/javascript' }));
				const w = new Worker(url, { type: 'module', name });
				URL.revokeObjectURL(url);
				b.workers.push(w);
				w.onmessage = (e) => { if (e.data.type === 'ready') resolve(w); else if (e.data.type === 'error') reject(new Error(e.data.text)); else if (e.data.type === 'log') say('BODY', e.data.text); };
				w.onerror = (e) => { e.preventDefault(); reject(new Error('worker: ' + (e.message || 'failed to start'))); };
				const own = wasm.slice(0), ownModel = model.slice(0);
				w.postMessage({ type: 'init', lib, loader, wasm: own, model: ownModel, handPort: port, maxFps: host.maxFps || 30 }, [own, ownModel, port]);
			});
			const [pose, hands] = await Promise.all([make('mwh-webcam-pose', poseModel, channel.port1), make('mwh-webcam-hands', handModel, channel.port2)]);
			alive();
			mem().i32[bw(BW.percent)] = 100;
			pose.onmessage = (e) => { if (e.data.type === 'body') onBody(b, e.data); else if (e.data.type === 'error') failBody(b, ERROR.Run, e.data.text); else if (e.data.type === 'crop' && b.cropWait) { b.cropWait(e.data.bitmap); b.cropWait = null; } };
			hands.onmessage = (e) => { if (e.data.type === 'hands') onHands(b, e.data); else if (e.data.type === 'error') failBody(b, ERROR.Run, e.data.text); };
			for (const w of b.workers) w.onerror = (e) => { e.preventDefault(); failBody(b, ERROR.Run, 'body worker: ' + e.message); };
			// (the pose worker reads its own copy of the camera's track; elsewhere than Chrome a picture per camera frame)
			b.track = stream.getVideoTracks()[0].clone();
			if (typeof MediaStreamTrackProcessor === 'function') {
				const proc = new MediaStreamTrackProcessor({ track: b.track, maxBufferSize: 1 });
				pose.postMessage({ type: 'frames', readable: proc.readable }, [proc.readable]);
			} else {
				let busy = false;
				const next = () => {
					if (body !== b || !video) return;
					video.requestVideoFrameCallback(() => {
						if (!busy && body === b) { busy = true; createImageBitmap(video).then((bitmap) => { busy = false; if (body === b) pose.postMessage({ type: 'bitmap', bitmap, cap: absMs() }, [bitmap]); else bitmap.close(); }, () => { busy = false; }); }
						next();
					});
				};
				next();
			}
			b.lastSeen = nowMs();
			bodySay(BODY_STATE.NoBody);
			say('BODY READY');
		} catch (e) {
			if (e === STOPPED || body !== b) return;
			failBody(b, ERROR.Assets, String(e && e.stack || e));
		}
	}
	function stopBody() {
		bodyRun++;
		if (body) {
			body.abort.abort();
			for (const w of body.workers) w.terminate();
			try { if (body.track) body.track.stop(); } catch (e) { /* stopped */ }
			body = null;
		}
		const m = mem();
		for (const i of [BW.fps, BW.latency, BW.poseMs, BW.handsMs]) m.f32[bw(i)] = 0;
		m.i32[bw(BW.percent)] = 0; m.i32[bw(BW.hands)] = 0;
		bodySay(BODY_STATE.Off, ERROR.None);
		faceRate();
	}
	function failBody(b, code, text) {
		if (body !== b) return;
		say('BODY ERROR', code, text);
		stopBody();
		bodySay(BODY_STATE.Error, code);
	}
	/** The pose worker's frame, written at once; a hand worker's result when it is back (about a frame later: the fingers lag the body by that) */
	function onBody(b, m) {
		if (body !== b) return;
		const i32 = mem().i32, f32 = mem().f32;
		const now = nowMs();
		if (m.found) b.lastSeen = now;
		Atomics.add(i32, bw(BW.seq), 1);   // (a sequence lock: the count is odd while the words change, the game takes a copy only between two equal even counts)
		i32[bw(BW.found)] = m.found ? 1 : 0;
		if (m.found) {
			f32.set(m.world, bw(BW.world)); f32.set(m.image, bw(BW.image));
			// (the nose and the eyes' outer corners to the face's worker: where to look for a face too small for its detector)
			const im = m.image;
			if (worker) worker.postMessage({ type: 'head', pts: [im[0], im[1], im[3], im[12], im[13], im[15], im[24], im[25], im[27]] });
		}
		// (a hand result holds for 250 ms, also over body frames that sent the hand worker no picture: the game ages it further, and the palm keeps one source)
		if (now - b.handsAt > 250) i32[bw(BW.hands)] = 0;
		f32[bw(BW.aspect)] = m.aspect;
		putF64(BODY_WORD + BW.cap, m.cap);
		b.fps.push(now); while (b.fps.length > 30) b.fps.shift();
		f32[bw(BW.fps)] = b.fps.length > 1 ? 1000 * (b.fps.length - 1) / (now - b.fps[0]) : 0;
		f32[bw(BW.latency)] = performance.timeOrigin + now - m.cap;
		f32[bw(BW.poseMs)] = m.ms;
		i32[bw(BW.frames)] = ++b.frames;
		Atomics.add(i32, bw(BW.seq), 1);
		// (no body for half a second: the game eases the body back to its clip)
		bodySay(m.found || now - b.lastSeen < 500 ? BODY_STATE.Live : BODY_STATE.NoBody);
		if (trace) say('B', JSON.stringify({ n: b.frames, seq: m.seq, t: Math.round(now * 10) / 10, cap: Math.round((m.cap - performance.timeOrigin) * 10) / 10, pose: +m.ms.toFixed(2),
			found: m.found, lat: +(performance.timeOrigin + now - m.cap).toFixed(1) }));
	}
	function onHands(b, h) {
		if (body !== b) return;
		const i32 = mem().i32, f32 = mem().f32;
		b.handsAt = nowMs();
		Atomics.add(i32, bw(BW.seq), 1);
		f32.set(h.world, bw(BW.handWorld)); f32.set(h.image, bw(BW.handImage));
		i32[bw(BW.hands)] = h.ok[0] | (h.ok[1] << 1);
		f32[bw(BW.handsMs)] = h.ms;
		Atomics.add(i32, bw(BW.seq), 1);
		if (trace) say('H', JSON.stringify({ seq: h.seq, t: Math.round(b.handsAt * 10) / 10, ms: +h.ms.toFixed(2), ok: h.ok }));
	}

	/** A run that failed (an old run, one that was stopped meanwhile, says nothing) */
	function fail(id, code, text) {
		if (id !== runId) return;
		say('ERROR', code, text);
		running = false;
		if (abort) { abort.abort(); abort = null; }
		release();
		setState(STATE.Error, code);
	}

	function release() {
		try { if (stream) stream.getTracks().forEach((t) => t.stop()); } catch (e) { /* stopped */ }
		stream = null;
		if (video) { try { video.pause(); video.srcObject = null; video.remove(); } catch (e) { /* gone */ } video = null; }
		// the worker ends with everything in it: the networks, a run in flight, the frames it holds
		if (worker) { worker.terminate(); worker = null; }
		faceSlow = false;
		stopBody();
		if (cancelWait) { cancelWait(); cancelWait = null; }
		clearInterval(watchdog); watchdog = 0;
		if (pv) { try { pv.el.remove(); } catch (e) { /* gone */ } pv = null; }
	}

	/** Turns everything off: the camera's tracks, the worker, a download in flight, the numbers; the state is Off (with the reason a tab hidden gives) */
	function stopRun(error) {
		const was = running;
		running = false; runId++;
		clearTimeout(hiddenTimer);
		if (abort) { abort.abort(); abort = null; }
		const tracks = stream ? stream.getTracks().length : 0;
		release();
		for (const w of [WORDS.confidence, WORDS.solveMs, WORDS.latencyMs, WORDS.fps, WORDS.grabMs]) putF(w, 0);
		put(WORDS.percent, 0); put(WORDS.calibration, 0);
		setState(STATE.Off, error || ERROR.None);
		put(WORDS.frame, 0);
		if (was) say('STOP', error === ERROR.Hidden ? 'the tab was hidden' : 'asked', 'camera tracks stopped:', tracks);
	}

	if (typeof document !== 'undefined') {
		// a hidden tab or a page being left must not keep the camera open (the camera's frames stall while the tab is hidden anyway)
		document.addEventListener('visibilitychange', () => {
			clearTimeout(hiddenTimer);
			lastFrameAt = nowMs();
			if (document.hidden && running) hiddenTimer = setTimeout(() => { if (document.hidden && running) stopRun(ERROR.Hidden); }, HIDDEN_MS);
		});
		addEventListener('pagehide', () => { if (running) stopRun(); });
	}

	// ---- the self-view: the camera's picture as the solver reads it (flipped when Mirror is on), only on this page; the browser draws it (no script per frame)
	const LED = { [STATE.Live]: '#1fd633', [STATE.Calibrating]: '#4ea3ff', [STATE.NoFace]: '#ff8c0d', [STATE.TooFar]: '#ffe61a' };
	const CAPTION = { [STATE.Calibrating]: 'Relax your face and look at the camera', [STATE.NoFace]: 'No face found: face the camera, with light on your face', [STATE.TooFar]: 'Move closer to the camera' };
	function makePreview() {
		const el = document.createElement('div');
		el.setAttribute('role', 'img'); el.setAttribute('aria-label', 'Your camera picture, shown only to you');
		el.style.cssText = 'position:fixed;left:16px;bottom:150px;z-index:20;width:' + PREVIEW_W + 'px;pointer-events:none;border:3px solid #888;border-radius:6px;overflow:hidden;background:#000;box-shadow:0 2px 10px rgba(0,0,0,.5)';
		const v = document.createElement('video');
		v.muted = true; v.playsInline = true; v.autoplay = true;
		v.style.cssText = 'display:block;width:100%;aspect-ratio:16/9;object-fit:cover';
		v.srcObject = stream;
		v.play().catch(() => { /* shown when the page allows */ });
		const label = document.createElement('div');
		label.style.cssText = 'font:11px/1.3 system-ui,sans-serif;color:#eee;background:rgba(0,0,0,.75);padding:3px 6px;min-height:30px';
		el.append(v, label);
		document.body.appendChild(el);
		return { el, video: v, label, state: -1 };
	}
	function updatePreview() {
		if (!pv) {
			if (!preview || !stream || !running || typeof document === 'undefined') return;
			if (curState !== STATE.Calibrating && curState !== STATE.Live && curState !== STATE.NoFace && curState !== STATE.TooFar) return;
			pv = makePreview();
		}
		// (with the body tracked the visitor stands back on purpose: a face too small to solve is said plainly, with no "move closer" against the body's "step back")
		const far = curState === STATE.TooFar && bodyOn && !!body;
		// (called with every solved frame: the page's styles are touched only when something shown changes)
		const key = curState + (far ? ':body' : '') + (preview ? '' : ':hidden') + (mirror ? ':mirror' : '');
		if (pv.state === key) return;
		pv.state = key;
		pv.el.style.display = preview ? '' : 'none';
		pv.video.style.transform = mirror ? 'scaleX(-1)' : '';
		pv.el.style.borderColor = far ? '#888' : LED[curState] || '#888';
		pv.label.textContent = far ? 'Face too small here for expressions; the body is tracked' : CAPTION[curState] || 'Your camera: only you see it';
	}

	/** The files (with the loading percent), then the worker with the networks ready (their shaders compiled) */
	async function loadAssets(id, signal) {
		const base = host.base;
		const alive = () => { if (id !== runId) throw STOPPED; };
		// ('no-store': the browser's HTTP cache keeps none of the 110 MB; the data worker holds them in memory, or in the data cache when the visitor chose to keep data)
		const text = async (name) => { const r = await fetch(base + name, { signal, cache: 'no-store' }); if (!r.ok) throw new Error(name + ' ' + r.status); return r; };
		const tables = await (await text('webcam_tables.json')).json();
		const assets = await (await text('webcam_assets.json')).json();
		alive();
		// the build of onnxruntime-web that suits the browser: with JSPI where the browser has it (a smaller file), else asyncify
		const jspi = typeof WebAssembly !== 'undefined' && typeof WebAssembly.Suspending === 'function';
		const lib = jspi ? 'ort.jspi.min.mjs' : 'ort.webgpu.min.mjs';
		const wasm = jspi ? 'ort-wasm-simd-threaded.jspi.wasm' : 'ort-wasm-simd-threaded.asyncify.wasm';
		const mjs = jspi ? 'ort-wasm-simd-threaded.jspi.mjs' : 'ort-wasm-simd-threaded.asyncify.mjs';
		const models = ['HeadPoseTracker', 'GenericRigSolver', 'FaceDetector'];
		const sizes = { ...assets.sizes };
		const total = [...models.map((n) => n + '.onnx'), wasm].reduce((s, n) => s + (sizes[n] || 0), 0);
		const done = {};
		const report = () => put(WORDS.percent, Math.min(99, Math.round(100 * Object.values(done).reduce((a, b) => a + b, 0) / Math.max(1, total))));
		const fetchBytes = async (name) => {
			const r = await text(name);
			const reader = r.body.getReader();
			const chunks = [];
			let at = 0;
			for (;;) {
				const { done: end, value } = await reader.read();
				if (end) break;
				chunks.push(value); at += value.length; done[name] = at; report();
			}
			const out = new Uint8Array(at);
			let o = 0;
			for (const c of chunks) { out.set(c, o); o += c.length; }
			return out.buffer;
		};
		const fetchText = async (name) => (await text(name)).text();
		// every file is asked for at once (the models and the runtime are most of the time); a Stop aborts them all
		const pending = [...models.map((n) => fetchBytes(n + '.onnx')), fetchBytes(wasm), fetchText(lib), fetchText(mjs), fetchText('mwh-webcam.mjs')];
		for (const p of pending) p.catch(() => {});   // (a stop or a failure leaves the others' rejections unread)
		const got = await Promise.all(pending);
		alive();
		const init = { type: 'init', models: Object.fromEntries(models.map((n, i) => [n, got[i]])), wasm: got[3], lib: got[4], mjs: got[5], mirror, maxFps: host.maxFps || 30,
			// (tests: ?mwhcam_head=N runs the head network on every N-th frame, ?mwhcam_detect=1 the face detector on every frame)
			headEvery: Math.max(1, Number(q.get('mwhcam_head')) || HEAD_EVERY), forceDetect: q.get('mwhcam_detect') === '1' };
		// the worker is this same file, run as a module worker (from the bytes already fetched: it needs no fetch of its own)
		selfText = got[6];
		const self_ = URL.createObjectURL(new Blob([got[6]], { type: 'text/javascript' }));
		const w = new Worker(self_, { type: 'module', name: 'mwh-webcam' });
		URL.revokeObjectURL(self_);
		worker = w;
		await new Promise((resolve, reject) => {
			cancelWait = () => reject(STOPPED);
			w.onmessage = (e) => { if (e.data.type === 'log') say('WORKER', e.data.text); else if (e.data.type === 'ready') resolve(); else if (e.data.type === 'error') reject(new Error(e.data.text)); };
			w.onerror = (e) => { e.preventDefault(); reject(new Error('worker: ' + (e.message || 'failed to start'))); };
			w.postMessage(init, [...Object.values(init.models), init.wasm]);
		});
		cancelWait = null;
		alive();
		T = tables;
		put(WORDS.percent, 100);
		const names = T.raw_names.join('\n');
		const bytes = new TextEncoder().encode(names);
		mem().u8.set(bytes, box + NAMES_AT);
		put(WORDS.count, T.raw_names.length);
		Atomics.store(mem().i32, word(WORDS.namesLen), bytes.length);
		T.fixedIdx = Object.entries(T.fixed).map(([name, v]) => [T.raw_names.indexOf(name), v]);
		smoothing = new Smoothing(T);
		gate = new FaceGate(T.raw_names.length);
		preIdx = PRE_NAMES.map((n) => T.raw_names.indexOf(n));
		raw = new Float32Array(T.raw_names.length);
		hold = new Float32Array(T.raw_names.length);
		shown = new Float32Array(T.raw_names.length);
		calIdx = T.calibration.map((nm) => T.raw_names.indexOf(nm));
		tongueIdx = T.raw_names.indexOf('CTRL_expressions_tongueOut');
		// the brow-raise controls the Brow boost scales (the solver's own output stays what Epic's gives at 1)
		browIdx = T.raw_names.map((n, i) => (/^CTRL_expressions_browRaise/.test(n) ? i : -1)).filter((i) => i >= 0);
		assetSizes = assets.sizes || {};
	}

	/** The camera's frames to the worker: Chrome hands the track's frame stream over whole (no work here per frame); elsewhere a picture per camera frame */
	function feedFrames(id) {
		const track = stream.getVideoTracks()[0];
		if (typeof MediaStreamTrackProcessor === 'function') {
			try {
				const proc = new MediaStreamTrackProcessor({ track, maxBufferSize: 1 });
				worker.postMessage({ type: 'frames', readable: proc.readable }, [proc.readable]);
				return 'stream';
			} catch (e) { say('frame stream not available:', String(e)); }
		}
		let busy = false;
		const next = () => {
			if (!running || id !== runId || !video) return;
			const got = (now, md) => {
				if (!running || id !== runId || !video) return;
				if (!busy) {
					busy = true;
					const cap = performance.timeOrigin + (md && md.captureTime || nowMs());
					createImageBitmap(video).then((bitmap) => { busy = false; if (worker && id === runId) worker.postMessage({ type: 'bitmap', bitmap, cap }, [bitmap]); else bitmap.close(); }, () => { busy = false; });
				}
				next();
			};
			if (video.requestVideoFrameCallback) video.requestVideoFrameCallback(got); else setTimeout(() => got(0, null), 1000 / 30);
		};
		next();
		return 'pictures';
	}

	/** The controls to the game, with the Brow boost applied after the calibration and the smoothing (so the held pose of a lost face is boosted too) */
	function write(values, info) {
		const m = mem();
		const at = word(WORDS.values);
		m.f32.set(values, at);
		if (browBoost !== 1) for (const i of browIdx) m.f32[at + i] = Math.min(1, values[i] * browBoost);
		putF(WORDS.confidence, info.score); putF(WORDS.solveMs, info.solveMs); putF(WORDS.latencyMs, info.latency); putF(WORDS.fps, info.fps); putF(WORDS.grabMs, info.grab);
		putF64(WORDS.writtenAt, performance.timeOrigin + nowMs());   // the game's clock is the same (Date-like ms)
		Atomics.add(m.i32, word(WORDS.frame), 1);
	}

	function beginCalibration(ms) {
		tongue.reset();
		calibrating = 1; calibSum = new Float32Array(T.raw_names.length); calibN = 0; calibTarget = ms; calibStart = 0;
	}

	/** A frame the worker solved: the GUI controls to the rig's, the neutral face, the smoothing, then the shared memory */
	function onFrame(id, m) {
		if (!running || id !== runId) return;   // stopped meanwhile: nothing of it is written
		const got = nowMs();
		lastFrameAt = got;
		const start = m.start - performance.timeOrigin, cap = m.cap - performance.timeOrigin;
		const dt = lastT ? Math.min(0.25, (start - lastT) / 1000) : 1 / 30;
		lastT = start;
		if (m.other) otherFaces = m.other;
		if (m.lost) {
			// no face: hold the last pose for half a second, then ease to the neutral face in half a second
			if (!lostSince) lostSince = start;
			const gone = (start - lostSince) / 1000;
			const held = gone < 0.5;   // (missed for less than the hold, as a far face often is for a frame: the pose and the state stay)
			const w = held ? 1 : Math.max(0, 1 - (gone - 0.5) / 0.5);
			if (last) { for (let i = 0; i < last.length; i++) hold[i] = last[i] * w; write(hold, { score: m.score, solveMs: m.timing.total, latency: nowMs() - cap, fps: held ? windowFps(nowMs()) : 0, grab: m.timing.grab }); }
			// a face missed for longer is said lost; one last seen in the far range (under CLOSE_PX, where the gate starts to doubt it) most
			// likely for its size: the visitor is told so ("move closer", or with the body tracked that the face is too small at this
			// distance), not to face the camera
			if (!held) setState(seenEye > 0 && seenEye < CLOSE_PX ? STATE.TooFar : STATE.NoFace);
			return;
		}
		if (lostSince) gate.reset(false);
		lostSince = 0;
		seenEye = m.eye || 0;
		if (stress) stress.next(m.gui, start);
		// (a value the 16-bit networks did not give as a number is the control's rest: a NaN would pass every clamp below as itself)
		for (let i = 0; i < m.gui.length; i++) if (!Number.isFinite(m.gui[i])) { m.gui[i] = T.gui_defaults[i] || 0; nonFinite++; }
		guiToRaw(T, m.gui, raw);
		// neutral calibration: the mean of the first frames the face is seen (the visitor holds a relaxed face), or on request
		if (calibrating) {
			if (!calibStart) calibStart = start;
			for (let i = 0; i < raw.length; i++) calibSum[i] += raw[i];
			if (m.mouth) tongue.cal.push(m.mouth);
			calibN++;
			put(WORDS.calibration, Math.min(100, Math.round(100 * (start - calibStart) / calibTarget)));
			if (start - calibStart >= calibTarget && calibN >= 5) {
				neutral = calibSum.map((v) => v / calibN); calibrating = 0; smoothing.reset(); tongue.finish(); put(WORDS.calibration, 100);
				say('NEUTRAL captured from', calibN, 'frames');
			}
		}
		if (neutral) {
			for (const i of calIdx) { const nv = neutral[i]; if (nv < 1) raw[i] = (raw[i] - nv) / (1 - nv * 1.0); }
		}
		smoothing.process(raw, dt);
		if (trace) for (let k = 0; k < preIdx.length; k++) pre[k] = preIdx[k] >= 0 ? Math.min(1, Math.max(0, raw[preIdx[k]])) : 0;   // (the trace: a few controls before the gate)
		if (!stress && gateOn) gate.process(raw, m.eye || 0, m.score, dt);
		const out = shown;   // (written over the last frame's, which `last` held: this one replaces it)
		for (let i = 0; i < raw.length; i++) out[i] = Math.min(1, Math.max(0, raw[i]));
		if (tongueIdx >= 0) out[tongueIdx] = tongue.update(calibrating ? null : m.mouth || null, m.eye || 0, dt) * (stress || !gateOn ? 1 : Math.min(1, gate.w));
		last = out;
		const end = nowMs();
		fpsWindow.push(end); while (fpsWindow.length > 30) fpsWindow.shift();
		const fps = windowFps(end);
		write(out, { score: m.score, solveMs: m.timing.total, latency: end - cap, fps, grab: m.timing.grab });
		setState(calibrating ? STATE.Calibrating : (m.far ? STATE.TooFar : STATE.Live));
		frameNo++;
		if (trace) {
			const ms = {};
			for (const k of ['grab', 'det', 'head', 'solve', 'total']) ms[k] = +m.timing[k].toFixed(2);
			ms.post = +(got - (m.done - performance.timeOrigin)).toFixed(2);   // (the worker's message waiting for the page's thread)
			say('F', JSON.stringify({ n: frameNo, w: Atomics.load(mem().i32, word(WORDS.frame)), t: Math.round(end * 10) / 10, cap: Math.round(cap * 10) / 10, ms,
				score: +m.score.toFixed(3), far: m.far, eye: +(m.eye || 0).toFixed(4), gw: +gate.w.toFixed(3), gk: +gate.k.toFixed(3), other: otherFaces, nan: nonFinite, pre: Array.from(pre, (v) => +v.toFixed(3)), tg: [+tongue.rel.toFixed(3), +tongue.raw.toFixed(3), +tongue.value.toFixed(3), +tongue.dark.toFixed(3)], calib: !!calibrating, c: Array.from(mem().f32.subarray(word(WORDS.values), word(WORDS.values) + out.length), (v) => +v.toFixed(3)), brow: browBoost }));
		}
	}

	return {
		/** Turns the webcam on: the permission prompt, the files, the networks; resolves when the first frame is being solved */
		async start() {
			if (running) return;
			running = true; const id = ++runId;
			abort = new AbortController();
			last = null; lostSince = 0; seenEye = 0; frameNo = 0; lastT = 0; neutral = null; calibrating = 0; fpsWindow.length = 0; otherFaces = 0; nonFinite = 0; if (gate) gate.reset(true);
			put(WORDS.percent, 0); put(WORDS.calibration, 0); put(WORDS.frame, 0); Atomics.store(mem().i32, word(WORDS.namesLen), 0);
			if (!window.isSecureContext || !navigator.mediaDevices || !navigator.mediaDevices.getUserMedia) return fail(id, ERROR.Insecure, 'no camera API (a secure page is needed)');
			if (!navigator.gpu) return fail(id, ERROR.NoWebGpu, 'no WebGPU');
			if (typeof Worker === 'undefined') return fail(id, ERROR.NoWebGpu, 'no module worker');
			// what the networks need first (a visitor without it is not asked for the camera): WebGPU, and 16-bit shaders (the networks are 16-bit)
			setState(STATE.Asking, ERROR.None);
			let adapter = null;
			try { adapter = await navigator.gpu.requestAdapter({ powerPreference: 'high-performance' }); } catch (e) { adapter = null; }
			if (id !== runId) return;
			if (!adapter) return fail(id, ERROR.NoWebGpu, 'no adapter');
			if (!adapter.features.has('shader-f16')) return fail(id, ERROR.NoShaderF16, 'the adapter has no shader-f16 (the networks are 16-bit)');
			// the camera next (its prompt is the visitor's answer); the files after it, so a refusal costs nothing
			let got;
			try {
				got = await navigator.mediaDevices.getUserMedia({ video: { width: { ideal: 1280 }, height: { ideal: 720 }, frameRate: { ideal: 30 }, facingMode: 'user' }, audio: false });
			} catch (e) {
				const name = e && e.name;
				return fail(id, name === 'NotAllowedError' || name === 'SecurityError' ? ERROR.Denied : name === 'NotFoundError' || name === 'OverconstrainedError' ? ERROR.NoCamera : ERROR.Busy, String(name));
			}
			if (id !== runId) { got.getTracks().forEach((t) => t.stop()); return; }   // stopped while the browser asked: the camera is let go at once
			stream = got;
			video = document.createElement('video');
			video.muted = true; video.playsInline = true; video.setAttribute('aria-hidden', 'true');
			video.style.cssText = 'position:fixed;left:-9999px;top:0;width:2px;height:2px;opacity:0;pointer-events:none';
			document.body.appendChild(video);
			video.srcObject = stream;
			setState(STATE.Loading);
			try { await video.play(); } catch (e) { return fail(id, ERROR.Busy, 'the camera did not play: ' + e); }
			if (id !== runId) return;
			const track = stream.getVideoTracks()[0];
			say('CAMERA opened t=' + nowMs().toFixed(1), 'label=' + (track && track.label), 'settings=' + JSON.stringify(track && track.getSettings ? track.getSettings() : {}));
			// (a camera unplugged or taken away ends its track: the run fails with its own reason; a stop of ours ended it after runId moved on)
			if (track) track.addEventListener('ended', () => fail(id, ERROR.Lost, 'the camera track ended'));
			try { await loadAssets(id, abort.signal); } catch (e) { if (id !== runId) return; return fail(id, ERROR.Assets, String(e && e.stack || e)); }
			if (id !== runId) return;
			worker.onmessage = (e) => {
				if (e.data.type === 'frame') onFrame(id, e.data);
				else if (e.data.type === 'error') fail(id, ERROR.Run, e.data.text);
				else if (e.data.type === 'crop' && cropWait) { cropWait(e.data.data); cropWait = null; }
			};
			worker.onerror = (e) => { e.preventDefault(); fail(id, ERROR.Run, 'worker: ' + e.message); };
			const how = feedFrames(id);
			if (bodyOn) startBody(id);
			say('READY', 'adapter', JSON.stringify({ v: adapter.info && adapter.info.vendor, a: adapter.info && adapter.info.architecture }), 'video', video.videoWidth + 'x' + video.videoHeight, 'frames', how);
			// (calibrationMs 0: no neutral face is taken, the controls are as the solver gives them: the tests of a clip that starts on an expression)
			const calParam = q.get('mwhcam_calib');   // (a test: the neutral face's time in ms; 0 takes none)
			const calMs = calParam !== null ? Number(calParam) : host.calibrationMs === undefined ? 1000 : host.calibrationMs;
			if (calMs > 0) { beginCalibration(calMs); setState(STATE.Calibrating); } else setState(STATE.Live);
			// a camera that sends nothing for a while (unplugged, taken by another program, a track that ended without its event) is lost: the panel says
			// so and the camera is let go, rather than a frozen self-view and "no face" (a hidden tab's frames stall: not counted)
			lastFrameAt = nowMs();
			watchdog = setInterval(() => {
				if (running && id === runId && !document.hidden && nowMs() - lastFrameAt > FRAME_WAIT_MS) fail(id, ERROR.Lost, `no camera frame for ${FRAME_WAIT_MS / 1000} s`);
			}, 500);
		},
		stop: () => stopRun(),
		/** The face as it is now becomes the neutral face (Epic's Capture Neutral Head Pose) */
		captureNeutral() { if (running && T && !calibrating) { beginCalibration(host.calibrationMs || 1000); setState(STATE.Calibrating); } },
		/** The picture flipped or not (the worker starts the next head crop from the flipped landmarks: the face detector does not run again) */
		setMirror(on) {
			on = !!on;
			if (on === mirror) return;
			mirror = on;
			if (worker) worker.postMessage({ type: 'mirror', on });
			updatePreview();
		},
		/** The self-view on or off (a small picture of the camera, on this page only) */
		setPreview(on) { preview = !!on; updatePreview(); },
		/** The Brow boost, 1 (Epic's output) to 2: the brow-raise controls are multiplied by it on their way to the game, then clamped to 1 */
		setBrowBoost(v) { v = Number(v); browBoost = Number.isFinite(v) ? Math.min(2, Math.max(1, v)) : 1; },
		/** The state, the error and the frame counter now (the shared memory's words) */
		status() { const m = mem(); return { state: Atomics.load(m.i32, word(WORDS.state)), error: m.i32[word(WORDS.error)], frames: Atomics.load(m.i32, word(WORDS.frame)) }; },
		/** The body and hands with the face (on, the default) or the face only (a test): the body's trackers start with the camera, or at once when it is on; off, they end and the body goes back to its clip */
		setBody(on) { on = !!on; if (on === bodyOn) return; bodyOn = on; if (!on) stopBody(); else if (running && T) startBody(runId); updatePreview(); faceRate(); },
		/** A test: the hands' last picture (an ImageBitmap, 512 x 256: the left hand on the left), null without the body's trackers */
		debugBodyCrop() { return body && body.workers[0] ? new Promise((r) => { body.cropWait = r; body.workers[0].postMessage({ type: 'crop' }); }) : Promise.resolve(null); },
		bodyStatus() { const m = mem(); return { state: Atomics.load(m.i32, bw(BW.state)), error: m.i32[bw(BW.error)], frames: m.i32[bw(BW.frames)], fps: m.f32[bw(BW.fps)] }; },
		/** A test: the solver's last input crop (planar RGB, 256 x 512, the network's scale) */
		debugCrop(kind) { return worker ? new Promise((r) => { cropWait = r; worker.postMessage({ type: 'crop', kind }); }) : Promise.resolve(null); },
	};
}
