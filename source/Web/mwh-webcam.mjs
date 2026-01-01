// The browser side of the Rig & Animate panel's Webcam (Docs/WEBCAM_ROUND.md): Epic's MetaHuman Animator realtime face solver, run
// in the page. It is loaded only when the visitor turns the webcam on (never in the first view); nothing here leaves the browser:
// the camera's frames are read into memory, solved, and dropped (no upload, no storage, no recording). The threads that see them have no
// network at all (noNetwork).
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
const HEAD = 256, SOLVER_W = 256, SOLVER_H = 512, DETECTOR = 300;
// The tongue's networks (Docs/CYCLE8_TONGUE.md). `net` is the one in use: TinyCLIP ViT-39M/16 (MIT licence), its weights 8 bits in a file of their own (.q8), trained on
// photos of many people. `old` is cycle 7's (CLIP ViT-B/16 and a linear head), used with ?mwhcam_tongue=old when the build still has its file.
// size: the network's input; grid: the pixels its picture is first sampled at, taps x taps samples each; side: the picture's side, in face
// sizes (net) or mouth widths (old); on, off: the probabilities at which the tongue shows and goes (TONGUE)
const TONGUE_IN = 224;
const TONGUE_NETS = {
	net: { files: ['TongueNet.onnx', 'TongueNet.q8'], grid: 144, taps: 2, side: 1.25, on: 0.3, off: 0.165 },
	old: { files: ['TongueClip.onnx'], grid: 128, taps: 1, side: 2.2, on: 0.41, off: 0.21 },
};
// The head network's landmarks this file reads by number: the outer lip line (56 points: the left corner, over the upper lip to the right corner
// at 28, under the lower lip back) and the eyes' outer corners (Epic's anchors for the face's size and the solver's level crop)
const LIPS = 838, LIP_COUNT = 56, EYE_A = 838 + 56, EYE_B = 838 + 86;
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
const BW = { seq: 0, state: 1, error: 2, percent: 3, frames: 4, fps: 5, latency: 6, poseMs: 7, handsMs: 8, hands: 9, aspect: 10, found: 11, cap: 12, world: 16, image: 148, handWorld: 280, handImage: 406, turn: 532 };   // (turn: 4 words: 1 when the face's network saw the head, then its yaw, pitch, roll: headTurn)
export const BODY_STATE = { Off: 0, Loading: 1, Live: 2, NoBody: 3, Error: 4 };
const HEAD_EVERY = 2;      // the head network runs on every second frame of a tracked face (the solver on every frame, cropped from the newest landmarks)
const MAX_IN_FLIGHT = 2;   // camera frames sent to the GPU and not back yet (the solver keeps the camera's rate while each waits behind the game's frames)
const PREVIEW_W = 224;     // the self-view's width in pixels
const HIDDEN_MS = 5000;    // a tab that stays hidden this long turns the camera off
const KEEP_MS = 300000;    // the solver waits this long after a Stop for the next start (its networks stay in the graphics card's memory)
const holdAt = (gone) => (gone < 0.5 ? 1 : Math.max(0, 1 - (gone - 0.5) / 0.5));   // a lost face's pose, this many seconds after: held for half a second, then eased to the neutral face in as long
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
 * flags (detector, mirror, from landmarks, tongue).
 * The tongue's mode (ours, flags.w = the grid's size, m's seventh number = 2 for the mean of 2 x 2 samples in each of its pixels): m maps a
 * grid of that size (the frame sampled bilinear, black outside, rounded to 8 bits, as OpenCV made the training pictures) and the crop reads the grid bilinear (half-pixel centres, edges clamped, as
 * PyTorch's resize did), out as (v / 255 - 0.5) sqrt 2 like the others.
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
fn tap(x: f32, y: f32) -> vec3<f32> {
	if (x < 0.0 || y < 0.0 || x > f32(p.size.z) - 1.0 || y > f32(p.size.w) - 1.0) { return vec3<f32>(0.0); }
	return level(i32(x), i32(y));
}
fn grid(i: f32, j: f32) -> vec3<f32> {
	if (given(6u) < 2.0) { return at(i, j); }
	return round((at(i + 0.25, j + 0.25) + at(i + 0.75, j + 0.25) + at(i + 0.25, j + 0.75) + at(i + 0.75, j + 0.75)) * 0.25);
}
fn at(i: f32, j: f32) -> vec3<f32> {
	let X = given(0u) * i + given(1u) * j + given(2u); let Y = given(3u) * i + given(4u) * j + given(5u);
	let x1 = floor(X); let y1 = floor(Y); let fx = X - x1; let fy = Y - y1;
	let top = tap(x1, y1) * (1.0 - fx) + tap(x1 + 1.0, y1) * fx;
	let bottom = tap(x1, y1 + 1.0) * (1.0 - fx) + tap(x1 + 1.0, y1 + 1.0) * fx;
	return round(top * (1.0 - fy) + bottom * fy);
}
@compute @workgroup_size(16, 16)
fn main(@builtin(global_invocation_id) id: vec3<u32>) {
	let tw = p.size.x; let th = p.size.y;
	if (id.x >= tw || id.y >= th) { return; }
	if (p.flags.w > 0u) {
		let g = f32(p.flags.w); let last = g - 1.0;
		let sx = clamp((f32(id.x) + 0.5) * g / f32(tw) - 0.5, 0.0, last); let sy = clamp((f32(id.y) + 0.5) * g / f32(th) - 0.5, 0.0, last);
		let i0 = floor(sx); let j0 = floor(sy); let i1 = min(i0 + 1.0, last); let j1 = min(j0 + 1.0, last);
		let fx = sx - i0; let fy = sy - j0;
		let s = (grid(i0, j0) * (1.0 - fx) + grid(i1, j0) * fx) * (1.0 - fy) + (grid(i0, j1) * (1.0 - fx) + grid(i1, j1) * fx) * fy;
		let v = (s / 255.0 - 0.5) * ${SQRT2};
		let n = tw * th; let i = id.y * tw + id.x;
		dst[i] = v.x; dst[n + i] = v.y; dst[2u * n + i] = v.z;
		return;
	}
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
// The tongue (ours, not Epic's: Docs/CYCLE8_TONGUE.md): a network that reads a picture of the mouth and gives the logit of a tongue that is out
// (Tools/webcam/tongue_net.py). The picture is made on the GPU as the network was trained on it: a square round the outer lip line's
// centre, level with the face, sampled at the net's grid (rounded to 8 bits) and that grid read at TONGUE_IN pixels (WARP_WGSL's tongue mode).
// The square's side is taken from the face, not from the mouth's width as in cycle 7: a pout or a turned head made that one shrink.

/** The tongue's picture: the map from its grid's pixels to the image's. Epic's eye corners run left to right on an upright face: their direction
 * is the face's own level at any roll, so a face upside down is turned upright (cycle 7 sorted them by x and lost it: `old`) */
function tongueMap(pts, net) {
	const old = net === TONGUE_NETS.old;
	let ax = pts[EYE_A * 2], ay = pts[EYE_A * 2 + 1], bx = pts[EYE_B * 2], by = pts[EYE_B * 2 + 1];
	if (old && bx < ax) { [ax, bx] = [bx, ax]; [ay, by] = [by, ay]; }
	const e = Math.hypot(bx - ax, by - ay) || 1, ux = (bx - ax) / e, uy = (by - ay) / e;
	let cx = 0, cy = 0;
	for (let i = LIPS; i < LIPS + LIP_COUNT; i++) { cx += pts[i * 2]; cy += pts[i * 2 + 1]; }
	cx /= LIP_COUNT; cy /= LIP_COUNT;
	// (the face's size: the eyes' outer corners apart, or 1.35 times the way from between them to the mouth: a turn shortens one, a nod the other)
	const unit = old ? Math.hypot(pts[LIPS * 2] - pts[(LIPS + 28) * 2], pts[LIPS * 2 + 1] - pts[(LIPS + 28) * 2 + 1])
		: Math.max(e, 1.35 * Math.hypot((ax + bx) / 2 - cx, (ay + by) / 2 - cy));
	const k = net.side * unit / net.grid;
	// crop (c, r) -> image: centre + k (c - G/2) u + k (r - G/2) v, v the eye line turned a quarter (down in the picture)
	const h = net.grid / 2;
	return [k * ux, -k * uy, cx - k * h * ux + k * h * uy, k * uy, k * ux, cy - k * h * uy - k * h * ux, net.taps];
}

/**
 * The network's weights from their 8-bit file (.q8, Tools/webcam/tongue_net.py): 'MWQ8', the header's length, the header (JSON: per tensor its
 * name, rows, columns and place), then per tensor one float32 scale a row and the rows' int8 numbers. Returned as the float16 bytes the graph
 * expects as its external data: a row has 256 possible numbers, so each is looked up.
 */
function tongueWeights(bytes) {
	const view = new DataView(bytes), text = new TextDecoder();
	if (text.decode(new Uint8Array(bytes, 0, 4)) !== 'MWQ8') throw new Error('TongueNet.q8 is not a weights file');
	const n = view.getUint32(4, true), head = JSON.parse(text.decode(new Uint8Array(bytes, 8, n)));
	const out = new Uint16Array(head.count), f = new Float32Array(1), u = new Uint32Array(f.buffer), half = new Uint16Array(256);
	const toHalf = (v) => {   // (to the nearest, ties to even; the scales are far from float16's limits, small numbers become its subnormal ones)
		f[0] = v;
		const x = u[0], sign = (x >>> 16) & 0x8000, e = ((x >>> 23) & 255) - 112;
		let m = x & 0x7fffff;
		if (e <= 0) {
			if (e < -10) return sign;
			m |= 0x800000;
			const s = 14 - e, r = m >>> s, rest = m & ((1 << s) - 1), mid = 1 << (s - 1);
			return sign | (r + (rest > mid || (rest === mid && (r & 1)) ? 1 : 0));
		}
		const r = (e << 10) | (m >>> 13), rest = m & 0x1fff;
		return sign | (r + (rest > 0x1000 || (rest === 0x1000 && (r & 1)) ? 1 : 0));
	};
	for (const t of head.tensors) {
		const scales = new Float32Array(bytes.slice(t.scales, t.scales + 4 * t.rows)), q = new Uint8Array(bytes, t.data, t.rows * t.cols);
		for (let r = 0, i = 0, o = t.at; r < t.rows; r++) {
			for (let k = 0; k < 256; k++) half[k] = toHalf(Math.fround((k < 128 ? k : k - 256) * scales[r]));
			for (let c = 0; c < t.cols; c++) out[o++] = half[q[i++]];
		}
	}
	return new Uint8Array(out.buffer);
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
	let slot = null, wake = null, source = 0;
	const put = (f) => { if (slot) slot.frame.close(); slot = f; if (wake) { const w = wake; wake = null; w(); } };
	return {
		put,
		/** The camera ends: the frame waiting is let go, and a stream still being read gives no more */
		stop() { source++; if (slot) { slot.frame.close(); slot = null; } },
		async take() { while (!slot) await new Promise((r) => { wake = r; }); const f = slot; slot = null; return f; },
		async pump(readable) {
			const reader = readable.getReader(), mine = ++source;
			for (;;) {
				const { value, done } = await reader.read();
				if (mine !== source) { if (value) value.close(); reader.cancel().catch(() => { /* ended */ }); return; }
				if (done) return;
				put({ frame: value, cap: absMs() });
			}
		},
	};
}

/** The libraries in a worker of this file reach no network: all they need is handed to them as bytes, and only the addresses made here (blob:, data:) are read. MediaPipe's library reports
 *  figures on its own use to Google once a minute (its version, the system, counts and times): refused the first time, it stops its timer */
export function noNetwork(scope) {
	const here = (what) => /^(blob|data):/.test(String(what && what.url || what)), refused = () => new TypeError('no network in the webcam worker');
	const own = scope.fetch, X = scope.XMLHttpRequest;
	scope.fetch = (what, how) => here(what) ? own.call(scope, what, how) : Promise.reject(refused());
	if (X) {
		const open = X.prototype.open;
		X.prototype.open = function (how, url, ...rest) { if (!here(url)) throw refused(); return open.call(this, how, url, ...rest); };
	}
	for (const k of ['WebSocket', 'WebTransport', 'EventSource']) if (k in scope) scope[k] = undefined;
}

// ---------------------------------------------------------------------------------------------------------------------------
// The worker: camera frames -> the three networks -> the solver's GUI controls, posted to the page

function workerMain() {
	let ort = null, S = null, gpu = null, tongueNet = null, mirror = true, minGap = 1000 / 30, lastT = 0, headEvery = HEAD_EVERY, forceDetect = false;
	let detected = false, points = null, seedBox = null, iw = 0, ih = 0;
	// The body tracker's nose and eyes (the page sends each sample's): where to look for a face too small for the detector (at body distance the
	// eyes are 20 to 30 pixels apart; the detector's picture is 300 pixels wide). Tried and the detector run in turn while no face is tracked
	let bodyHead = null;
	const frames = frameSlot();   // the newest camera frame not solved yet
	let run = 0;   // the page's run the frames are of (it goes back with each result)

	async function init(m) {
		// (before the first wait: a Mirror clicked or a rate changed while the networks are made comes as a message of its own, and must hold)
		mirror = m.mirror; minGap = 1000 / m.maxFps; headEvery = m.headEvery; forceDetect = m.forceDetect;
		const url = (text) => URL.createObjectURL(new Blob([text], { type: 'text/javascript' }));
		ort = await import(url(m.lib));
		ort.env.wasm.numThreads = 1;
		ort.env.wasm.proxy = false;
		ort.env.wasm.wasmBinary = m.wasm;
		ort.env.wasm.wasmPaths = { mjs: url(m.mjs) };
		const t0 = nowMs();
		tongueNet = TONGUE_NETS[m.tongue] || null;
		const onGpu = { executionProviders: ['webgpu'], graphOptimizationLevel: 'all', logSeverityLevel: 3 };
		// the face detector on the CPU: 53 of its nodes (Clip) have no WebGPU kernel, and each one's round trip made it 190 ms on WebGPU against 38 ms on the CPU
		const onCpu = { executionProviders: ['wasm'], graphOptimizationLevel: 'all', logSeverityLevel: 3 };
		S = {
			// (the networks' outputs stay on the GPU: the solver's crop is made there from the head's landmarks; both come back in one read)
			HeadPoseTracker: await ort.InferenceSession.create(new Uint8Array(m.models.HeadPoseTracker), { ...onGpu, preferredOutputLocation: 'gpu-buffer' }),
			GenericRigSolver: await ort.InferenceSession.create(new Uint8Array(m.models.GenericRigSolver), { ...onGpu, preferredOutputLocation: 'gpu-buffer' }),
			FaceDetector: await ort.InferenceSession.create(new Uint8Array(m.models.FaceDetector), onCpu),
			// the tongue (Docs/CYCLE8_TONGUE.md), its logit left on the GPU and read with the solver's controls
			Tongue: tongueNet ? await ort.InferenceSession.create(new Uint8Array(m.models[tongueNet.files[0]]), { ...onGpu, preferredOutputLocation: 'gpu-buffer',
				...(tongueNet.files[1] ? { externalData: [{ path: tongueNet.files[1], data: tongueWeights(m.models[tongueNet.files[1]]) }] } : {}) }) : null,
		};
		// onnxruntime's own GPU device: the crops are written into buffers the networks read where they are (no upload, no read of the picture)
		let device = ort.env.webgpu.device;
		if (device && typeof device.then === 'function') device = await device;
		if (!device || typeof device.createComputePipeline !== 'function') throw new Error('onnxruntime gave no WebGPU device');
		const made = nowMs() - t0;
		// (a graphics device that is gone, as after a driver's reset, takes the networks with it: said at once, also while they wait for the next run)
		if (device.lost) device.lost.then((x) => postError('the graphics device was lost: ' + (x && x.message)));
		gpu = gpuSteps(device);
		// the first run of each compiles its shaders: done before the face shows (the crops' buffers start at 0)
		const h = await S.HeadPoseTracker.run({ input: gpu.input('head') });
		for (const t of Object.values(h)) t.dispose();
		for (const t of Object.values(await S.GenericRigSolver.run({ input: gpu.input('solver') }))) t.dispose();
		if (S.Tongue) for (const t of Object.values(await S.Tongue.run({ picture: gpu.input('tongue') }))) t.dispose();
		await S.FaceDetector.run({ input: new ort.Tensor('float32', new Float32Array(3 * DETECTOR * DETECTOR), [1, 3, DETECTOR, DETECTOR]) });
		postMessage({ type: 'log', text: `networks made in ${made.toFixed(0)} ms, first runs (shader compile) ${(nowMs() - t0 - made).toFixed(0)} ms` });
	}

	/** The GPU steps on onnxruntime's device: the camera frame as a texture, the crops (WARP_WGSL) into the networks' input buffers, and reads */
	function gpuSteps(device) {
		const U = GPUBufferUsage;
		const module = device.createShaderModule({ code: WARP_WGSL });
		const pipeline = device.createComputePipeline({ layout: 'auto', compute: { module, entryPoint: 'main' } });
		const layout = pipeline.getBindGroupLayout(0);
		const sizes = { det: [DETECTOR, DETECTOR], head: [HEAD, HEAD], solver: [SOLVER_W, SOLVER_H], tongue: [TONGUE_IN, TONGUE_IN] };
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
			/** One crop into a network's input (kind det, head, solver or tongue); m: the crop's map (the tongue's: its grid's), or with lm (the head network's landmarks buffer) the head crop's map */
			warp(kind, m, lm) {
				const [tw, th] = sizes[kind];
				for (let i = 0; i < 7; i++) uniformF[i] = m[i] || 0;
				uniformU[8] = tw; uniformU[9] = th; uniformU[10] = texW; uniformU[11] = texH;
				uniformU[12] = kind === 'det' ? 1 : 0; uniformU[13] = mirror ? 1 : 0; uniformU[14] = lm ? 1 : 0; uniformU[15] = kind === 'tongue' ? tongueNet.grid : 0;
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
	/** The newest tongue picture's map and, once it is back, its logit (for debugCrop only: Tools/webcam/tongue/page_check.py) */
	let lastTongue = null;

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
	async function submit(mHead, timing, runHead, mTongue) {
		let t = nowMs();
		if (runHead) {
			gpu.warp('head', mHead);
			const h = await S.HeadPoseTracker.run({ input: gpu.input('head') }, ['landmarks', 'score', 'head_pose']);   // (its joints are not used)
			// (the work that reads the older outputs is queued already: they can go back to onnxruntime. Only here: the loop alone calls this, so no
			// frame is between its two networks. A Mirror click or a lost face lets them be: the next frame, untracked, runs the head network anyway)
			if (lastHead) { lastHead.lm.dispose(); lastHead.score.dispose(); lastHead.turn.dispose(); }
			lastHead = { lm: h.landmarks, score: h.score, turn: h.head_pose, mHead };
		}
		timing.head = nowMs() - t;
		t = nowMs();
		const H = lastHead;
		let s = null, tg = null, back, T = null;
		try {
			gpu.warp('solver', H.mHead, H.lm.gpuBuffer);
			s = await S.GenericRigSolver.run({ input: gpu.input('solver') });
			const list = [[s.controls.gpuBuffer, bytesOf(s.controls)]];
			if (runHead) list.push([H.lm.gpuBuffer, bytesOf(H.lm)], [H.score.gpuBuffer, 4], [H.turn.gpuBuffer, 36]);
			timing.solve = nowMs() - t;
			// (the tongue, on the head network's frames of a tracked face: its picture cut where the lips were, the logit read with the rest)
			if (runHead && mTongue && S.Tongue) {
				const t1 = nowMs();
				gpu.warp('tongue', mTongue);
				T = lastTongue = { map: mTongue, logit: null };
				tg = await S.Tongue.run({ picture: gpu.input('tongue') });
				list.push([tg.tongue.gpuBuffer, 4]);
				timing.tongue = nowMs() - t1;
			}
			back = gpu.read(list);
			if (T) back.then((all) => { T.logit = all[all.length - 1][0]; }, () => {});   // (the tongue's logit is the last one asked for)
		} finally {
			if (s) s.controls.dispose();
			if (tg) tg.tongue.dispose();
		}
		// (wrapped: an async function would wait for a promise it returns)
		return { result: back.then(([controls, lm, sc, turn, tongue]) => ({ controls, lm: lm || null, score: sc ? sc[0] : null, turn: turn || null, mHead: H.mHead, tongue: tongue ? tongue[0] : null })) };
	}

	/** The newest head network outputs (on the GPU, with the head crop they came from): the frames that skip the head network crop the solver from them */
	let lastHead = null, sinceHead = 0;
	/** The picture flipped or not. The tracked face is where the flipped landmarks are, so the next head crop starts from their box: the face detector does not run again */
	function setMirror(on) {
		if (on === mirror) return;
		mirror = on;
		gen++;   // (frames in flight were read unflipped: their results are dropped)
		if (detected && points && iw) {
			let x1 = Infinity, x2 = -Infinity, y1 = Infinity, y2 = -Infinity;
			for (let i = 0; i < points.length; i += 2) { const x = iw - points[i], y = points[i + 1]; if (x < x1) x1 = x; if (x > x2) x2 = x; if (y < y1) y1 = y; if (y > y2) y2 = y; }
			seedBox = [x1 / iw, y1 / ih, x2 / iw, y2 / ih];
			detected = false;
		}
	}

	/** A camera's end, and the start of a run: nothing of the last picture is kept (frames in flight are dropped, the face is looked for anew) */
	function forget() { gen++; detected = false; seedBox = null; bodyHead = null; lastT = 0; }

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
			const msg = { type: 'frame', run, cap: f.cap, start, done, timing, score: lastScore, lost: false, far: lastFar, eye: lastEye, gui: Float32Array.from(res.controls) };
			postMessage(msg, [msg.gui.buffer]);
			return;
		}
		const msg = { type: 'frame', run, cap: f.cap, start, done, timing, score: res ? res.score : 0, lost: true, far: false };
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
				detected = false; gen++;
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
			const lines = mouthLines(pts);
			if (res.turn) { const t = headTurn(res.turn, pts); if (Number.isFinite(t[0] + t[1] + t[2])) msg.turn = t; }
			if (Number.isFinite(lines[0] + lines[1])) msg.mouth = lines;   // (the lips, on the head network's frames)
			// (the tongue on the head network's frames: the probability that it is out goes with the controls)
			if (res.tongue !== null && Number.isFinite(res.tongue)) msg.tongue = [1 / (1 + Math.exp(-res.tongue))];
			postMessage(msg, [msg.gui.buffer]);
			return;
		}
		if (res) { detected = false; gen++; }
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
			const g = gen;   // (what comes of this frame is dropped when the picture is flipped, or the camera ends, before it is back)
			let mHead, mTongue = null;
			// the head crop from the newest landmarks back from the GPU (Epic's tracker takes the last frame's; here up to MAX_IN_FLIGHT frames back)
			const tracked = detected;
			if (detected) { mHead = pointsTransform(points, HEAD, HEAD); if (tongueNet) mTongue = tongueMap(points, tongueNet); }
			else if (seedBox) { mHead = bboxTransform(seedBox, iw, ih, HEAD, 'sparse'); seedBox = null; }
			else if (!(mHead = bodySeed())) {   // (the body sees a head: the face is looked for there only, one person)
				mHead = await detect(timing);
				if (g !== gen) continue;   // (looked for in a picture since flipped, or of a camera that ended)
				if (!mHead) { timing.total = absMs() - start; postMessage({ type: 'frame', run, cap: f.cap, start, done: absMs(), timing, score: 0, lost: true, far: false }); continue; }
			}
			timing.grab = nowMs() - t;
			let back;
			// the head network on every headEvery-th frame of a tracked face (and always on a face just found); the others crop the solver from its last landmarks
			const runHead = !tracked || !lastHead || ++sinceHead >= headEvery;
			if (runHead) sinceHead = 0;
			try { back = await submit(mHead, timing, runHead, mTongue); } catch (x) { postError('solve: ' + why(x)); return; }
			inFlight++;
			back.result.then((res) => settle(g, res, f, start, timing), (x) => postError('solve: ' + why(x))).finally(release);
		}
	}

	self.onmessage = (e) => {
		const m = e.data;
		if (m.type === 'init') init(m).then(() => { postMessage({ type: 'ready' }); loop().catch((x) => postError('solve: ' + why(x))); }, (x) => postError('init: ' + why(x)));
		else if (m.type === 'frames') frames.pump(m.readable).catch((x) => postError('frames: ' + x));
		else if (m.type === 'bitmap') frames.put({ frame: m.bitmap, cap: m.cap });
		else if (m.type === 'run') { frames.stop(); forget(); run = m.run; mirror = m.mirror; minGap = 1000 / m.maxFps; }
		else if (m.type === 'pause') { frames.stop(); forget(); }
		else if (m.type === 'mirror') setMirror(!!m.on);
		else if (m.type === 'fps') minGap = 1000 / m.fps;
		else if (m.type === 'head') bodyHead = { pts: m.pts, at: absMs() };
		else if (m.type === 'crop') { const k = m.kind || 'solver', [w, h] = gpu.sizes[k], L = k === 'tongue' ? lastTongue : null;   // (a test: the last input of the solver, or the tongue's with its map and its logit)
			gpu.read([[gpu.out[k], 3 * w * h * 4]]).then(async ([v]) => { for (let i = 0; L && L.logit === null && i < 100; i++) await new Promise((r) => setTimeout(r, 10)); postMessage({ type: 'crop', data: Float32Array.from(v), map: L && L.map, logit: L && L.logit }); }); }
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
	noNetwork(self);
	if (self.name === 'mwh-webcam-pose') bodyWorkerMain('pose');
	else if (self.name === 'mwh-webcam-hands') bodyWorkerMain('hands');
	else workerMain();
}

// ---------------------------------------------------------------------------------------------------------------------------
/**
 * A test's poses (?mwhcam_script=<seed>[,<hold ms>], create): a seeded sequence of the mouth's, the jaw's and the tongue's GUI controls, each
 * held `hold` ms (700 by default): the first four at rest, then at rest or talking (kind 0), an open mouth with the tongue inside it (1) or
 * the tongue out (2), so that every picture of the character has its tongue's controls known (Docs/CYCLE6.md, Webcam tongue and lips).
 */
function makeScript(spec, say) {
	const [seedText, holdText] = String(spec).split(',');
	let s = (parseInt(seedText, 10) || 1) >>> 0;
	const rnd = () => { s = (s + 0x6D2B79F5) >>> 0; let t = s; t = Math.imul(t ^ (t >>> 15), t | 1); t ^= t + Math.imul(t ^ (t >>> 7), t | 61); return ((t ^ (t >>> 14)) >>> 0) / 4294967296; };
	const hold = +holdText || 700;
	const U = (a, b) => a + (b - a) * rnd();
	const some = (p, a, b) => (rnd() < p ? U(a, b) : 0);
	let idx = null, vec = null, until = 0, n = 0;
	return {
		next(T, gui, t) {
			if (!idx) idx = Object.fromEntries(T.gui_names.map((name, i) => [name, i]));
			if (!vec || t >= until) {
				vec = Float32Array.from(T.gui_defaults);
				const set = (name, v) => { const i = idx[name]; if (i !== undefined) { const [lo, hi] = T.gui_ranges[i]; vec[i] = Math.min(hi, Math.max(lo, v)); } };
				const both = (stem, v) => { set('CTRL_L_' + stem, v * U(0.85, 1.15)); set('CTRL_R_' + stem, v * U(0.85, 1.15)); };
				const r = rnd();
				const kind = n < 4 ? -1 : r < 0.45 ? 2 : r < 0.8 ? 1 : 0;
				const big = kind === 1 ? 0.8 : 0.5;
				const p = { n, t: +t.toFixed(1), kind: Math.max(0, kind) };
				if (kind >= 0) {
					// (the rig's lips stay shut over a tongue out with the jaw closed: out with the jaw open a quarter at least)
					p.jaw = kind === 1 ? U(0.2, 1) : kind === 2 ? U(0.25, 0.8) : some(0.6, 0, 0.3);
					set('CTRL_C_jaw.ty', p.jaw);
					if (kind === 1) set('CTRL_C_jaw_openExtreme.ty', some(0.2, 0, 1));
					for (const stem of ['mouth_cornerPull.ty', 'mouth_stretch.ty', 'mouth_lowerLipDepress.ty', 'mouth_upperLipRaise.ty', 'mouth_funnelU.ty', 'mouth_funnelD.ty', 'mouth_purseU.ty', 'mouth_purseD.ty', 'mouth_cornerDepress.ty', 'mouth_dimple.ty']) both(stem, some(0.3, 0, big));
					if (kind === 1 && rnd() < 0.6) {   // (the tongue inside the open mouth: in, or moved about behind the teeth)
						set('CTRL_C_tongue_inOut.ty', U(0, 0.6)); set('CTRL_C_tongue_move.ty', some(0.5, -1, 1)); set('CTRL_C_tongue_move.tx', some(0.5, -1, 1));
						set('CTRL_C_tongue_tipMove.ty', some(0.4, -1, 1));
					}
					if (kind === 2) {
						p.out = U(0.45, 1); set('CTRL_C_tongue_inOut.ty', -p.out);
						p.up = some(0.5, -1, 1); p.left = some(0.5, -1, 1); set('CTRL_C_tongue_move.ty', p.up); set('CTRL_C_tongue_move.tx', p.left);
						p.tipUp = some(0.3, -1, 1); p.tipLeft = some(0.3, -1, 1); set('CTRL_C_tongue_tipMove.ty', p.tipUp); set('CTRL_C_tongue_tipMove.tx', p.tipLeft);
						set('CTRL_C_tongue_wideNarrow.ty', some(0.3, -1, 1)); set('CTRL_C_tongue_roll.ty', some(0.1, 0, 1));
					}
				}
				for (const k of Object.keys(p)) if (typeof p[k] === 'number' && k !== 'n' && k !== 'kind' && k !== 't') p[k] = +p[k].toFixed(3);
				say('SCRIPT', JSON.stringify(p));
				until = t + hold; n++;
			}
			gui.set(vec);
		},
	};
}

// ---------------------------------------------------------------------------------------------------------------------------
// The jaw's extreme from the jaw's opening (create's onFrame): 0 up to JAW_EXTREME.from, JAW_EXTREME.gain from JAW_EXTREME.to (Epic's Face
// ROM: its yawn has jawOpen 0.9 to 1 with jawOpenExtreme 0.7 to 0.84; the realtime solver gives that yawn jawOpen 0.92 and no extreme)
const JAW_EXTREME = { from: 0.6, to: 0.95, gain: 0.8 };
const jawExtreme = (jaw) => JAW_EXTREME.gain * Math.min(1, Math.max(0, (jaw - JAW_EXTREME.from) / (JAW_EXTREME.to - JAW_EXTREME.from)));

// ---------------------------------------------------------------------------------------------------------------------------
// The mouth, checked against the lips the head network sees (ours; Docs/WEBCAM_ROUND.md, Cycle 8)

/**
 * The head's turn in the picture the network saw (degrees): yaw to the picture's right, pitch down, roll with the picture's right side down. Yaw and
 * pitch from the head network's rotation (its 3 x 3, row by row: the nose tip's place follows [0][2] with r 0.97 to 0.99, [1][2] with 0.93 to
 * 0.97); its crop is level with the eyes, so the roll is the eye line's.
 */
function headTurn(r, pts) {
	let a = EYE_A * 2, b = EYE_B * 2;
	if (pts[b] < pts[a]) [a, b] = [b, a];
	const deg = 180 / Math.PI, asin = (v) => Math.asin(Math.min(1, Math.max(-1, v))) * deg;
	return [asin(r[2]), asin(-r[5]), Math.atan2(pts[b + 1] - pts[a + 1], pts[b] - pts[a]) * deg];
}
/** How far the relaxed face's turn is taken for the camera's own place (degrees: yaw, pitch, roll); more is the visitor looking elsewhere */
const TURN_REST = [15, 20, 6], TURN_FRESH_MS = 300;

/** The lips' opening and the outer lip lines apart, over the eyes' distance, level with the eyes, from the head network's landmarks in the picture */
const INNER_UP = [980, 1110], INNER_LOW = [1110, 1230];   // (the inner lines of the upper and the lower lip)
function mouthLines(pts) {
	let a = EYE_A * 2, b = EYE_B * 2;
	if (pts[b] < pts[a]) [a, b] = [b, a];
	const ex = pts[b] - pts[a], ey = pts[b + 1] - pts[a + 1], e = Math.hypot(ex, ey) || 1, c = ex / e, s = ey / e;
	const x = (i) => pts[i * 2] * c + pts[i * 2 + 1] * s, y = (i) => pts[i * 2 + 1] * c - pts[i * 2] * s;
	const mid = (x(LIPS) + x(LIPS + 28)) / 2;
	const at = ([lo, hi]) => { let best = lo, d = Infinity; for (let i = lo; i < hi; i++) { const k = Math.abs(x(i) - mid); if (k < d) { d = k; best = i; } } return y(best); };
	return [(at(INNER_LOW) - at(INNER_UP)) / e, (y(LIPS + 42) - y(LIPS + 14)) / e];
}

/**
 * The neutral face: the most relaxed moment seen so far, not whatever the first second shows. A camera turned on in the middle of a word, a
 * laugh or a yawn made that the neutral, and the same expression gave nothing afterwards (a laugh's open mouth: 12 % of it arrived; 88 % so).
 * How relaxed: the calibrated controls' sum, as the solver gives them, and the lips' opening. The first second gives a neutral from its most
 * relaxed third; a later moment (RELAX.windowS) that is clearly more relaxed takes its place, eased in. Controls that a relaxed face does not
 * show (the jaw open: 0.15 at most over 20 people) are capped. The visitor's own Capture is taken as it is and kept.
 */
const RELAX = { windowS: 0.4, better: 0.5, spread: 3, tau: 0.4, opening: 20, most: 0.06, shut: 0.03,
	caps: { jawOpen: 0.2, jawOpenExtreme: 0, mouthLowerLipDepress: 0.1, mouthFunnelU: 0.15, mouthFunnelD: 0.15, mouthStretch: 0.15 } };
class Relaxed {
	constructor(names, calIdx) {
		this.n = names.length; this.cal = calIdx; this.cap = new Float32Array(this.n).fill(Infinity); this.free = [];
		for (const [k, v] of Object.entries(RELAX.caps)) for (const e of ['', 'L', 'R']) { const i = names.indexOf('CTRL_expressions_' + k + e); if (i >= 0) this.cap[i] = v; }
		this.reset();
	}
	reset() { this.buf = []; this.face = null; this.to = null; this.cost = Infinity; this.rest = [0, 0, 0]; this.restTo = [0, 0, 0]; this.turn = [0, 0, 0]; this.turnTo = [0, 0, 0]; this.t = 0; this.taken = 0; this.fixed = false; }
	/** A frame: the controls as solved, the lips' lines; first: the first second (Calibrating) is still on, its end takes the first neutral */
	step(raw, mouth, turn, dt, first) {
		if (this.fixed) return;
		this.t += dt;
		let cost = 0;
		for (const i of this.cal) cost += Math.abs(raw[i]);
		const f = this.free.pop() || { raw: new Float32Array(this.n) };
		f.raw.set(raw); f.cost = cost + (mouth ? RELAX.opening * Math.max(0, mouth[0]) : 0); f.open = mouth ? mouth[0] : 0; f.apart = mouth ? mouth[1] : 0; f.t = this.t;
		for (let i = 0; i < 3; i++) f['turn' + i] = turn ? turn[i] : 0;
		this.buf.push(f);
		if (first) return;
		if (!this.face) {
			const b = this.buf.slice().sort((p, q) => p.cost - q.cost);
			this.take(b.slice(0, Math.max(3, Math.floor(b.length / 3))));
			this.face = this.to.slice(); this.rest = this.restTo.slice(); this.turn = this.turnTo.slice();
		}
		while (this.buf.length && this.buf[0].t < this.t - RELAX.windowS) this.free.push(this.buf.shift());
		let sum = 0, lo = Infinity, hi = -Infinity;
		for (const b of this.buf) { sum += b.cost; lo = Math.min(lo, b.cost); hi = Math.max(hi, b.cost); }
		if (this.buf.length >= 4 && this.t - this.buf[0].t > 0.7 * RELAX.windowS && sum / this.buf.length < this.cost - RELAX.better && hi - lo < RELAX.spread) this.take(this.buf);
		const a = Math.min(1, dt / RELAX.tau);
		for (let i = 0; i < this.n; i++) this.face[i] += (this.to[i] - this.face[i]) * a;
		for (let i = 0; i < 3; i++) { this.rest[i] += (this.restTo[i] - this.rest[i]) * a; this.turn[i] += (this.turnTo[i] - this.turn[i]) * a; }
	}
	take(frames) {
		const n = frames.length, mean = (k) => frames.reduce((s, f) => s + f[k], 0) / n;
		this.cost = mean('cost'); this.taken++;
		this.to = new Float32Array(this.n);
		for (const f of frames) for (let i = 0; i < this.n; i++) this.to[i] += f.raw[i] / n;
		for (let i = 0; i < this.n; i++) this.to[i] = Math.min(this.to[i], this.cap[i]);
		this.restTo = Relaxed.rest(mean('open'), mean('apart'));
		this.turnTo = TURN_REST.map((most, i) => Math.min(most, Math.max(-most, mean('turn' + i))));
	}
	/** The relaxed face's lips: the opening, the outer lines apart, and what those would be with the lips shut (a relaxed mouth may stand open a little) */
	static rest(open, apart) { return [Math.min(RELAX.most, Math.max(0, open)), apart, apart - Math.max(0, open - RELAX.shut)]; }
	/** The visitor's own neutral (Capture): the mean of its frames as it is, kept */
	keep(face, mouth, turn) { this.face = face; if (turn) this.turn = turn; this.rest = mouth ? Relaxed.rest(mouth[0], mouth[1]) : this.rest; this.fixed = true; this.taken++; }
}

/**
 * The mouth opens as far as the person's. What the controls open on the characters is known (LIPS_BY, eye distances: a linear fit over six
 * characters' rigs and eleven clips' controls, 0.018 off in the mean); what the person's lips do is in the head network's landmarks. The part missing
 * between the outer lip lines goes to the upper lip, the jaw with its extreme and the lower lip; the part missing in the opening alone, to a
 * thinner lower lip (a mouth opened wide stretches the lips thin, which Epic's solver does not give). The shares are learned slowly (FOLLOW.tau)
 * and let go fast (FOLLOW.down), scaled by the opening itself: no jitter of the landmarks and no delay in the mouth, and none of it on a shut one.
 */
const LIPS_BY = { jawOpen: [0.255, 0.265], jawOpenExtreme: [0.098, 0.095], mouthLowerLipDepress: [0.113, 0.084], mouthUpperLipRaise: [0.121, 0.108],
	mouthFunnelU: [0.072, 0.084], mouthFunnelD: [0.081, 0.084], mouthLowerLipRollIn: [-0.113, -0.172], jawChinRaiseD: [-0.1, -0.118] };
const FOLLOW = { most: 0.2, thin: 0.04, tau: 0.25, down: 0.08, start: 0.04, full: 0.12, upper: 0.3, upperMost: 0.5, thinBy: 0.031, thinDown: 0.4, minEye: 64 };
/**
 * Lips pressed together: Epic's solver gives a twentieth of it (the Face ROM's mouthLipsPress 0.55 comes back as 0.04), but the outer lip lines of a
 * shut mouth come closer than the neutral face's. What the controls do not give of that (over PRESS.dead) rolls the lips in and presses them: the
 * three controls at 1 bring the lines PRESS.by closer (the rigs' mean).
 */
const PRESS = { dead: 0.015, by: 0.15, most: 0.8, tau: 0.12, down: 0.08, shut: 0.02, open: 0.06 };
/** Cheeks puffed: the solver sees it surely but gives a fifth of it (the Face ROM's 1 comes back as 0.2, r 0.88; 0.00 while talking): PUFF.gain times what is over PUFF.from */
const PUFF = { from: 0.05, gain: 3.5 };
class Follow {
	constructor(names) {
		const ix = (n) => names.indexOf('CTRL_expressions_' + n), two = (n) => [ix(n + 'L'), ix(n + 'R')];
		this.jaw = ix('jawOpen'); this.ext = ix('jawOpenExtreme'); this.low = two('mouthLowerLipDepress'); this.up = two('mouthUpperLipRaise'); this.thin = two('mouthLipsThinD');
		this.rolls = [...two('mouthLipsPress'), ...two('mouthUpperLipRollIn'), ...two('mouthLowerLipRollIn')];
		this.w = [];
		for (const [k, v] of Object.entries(LIPS_BY)) if (ix(k) >= 0) this.w.push([ix(k), ...v]); else for (const i of two(k)) this.w.push([i, v[0] / 2, v[1] / 2]);
		this.reset();
	}
	reset() { this.apart = 0; this.more = 0; this.press = 0; this.since = 0; }
	/** out: the controls to be written, changed in place; want: the person's opening and outer lines over the neutral face's, and the outer lines over the shut mouth's (null: not seen on this frame); weight: 0 to 1 */
	step(out, want, dt, weight, press) {
		let ho = 0, ha = 0;
		for (const [i, o, a] of this.w) { ho += o * out[i]; ha += a * out[i]; }
		const thinner = Math.max(0, -ha);   // (the outer lines closer than at rest, by the controls themselves)
		ho = Math.max(0, ho); ha = Math.max(0, ha);
		const share = Math.min(1, ho / FOLLOW.full);
		this.since += dt;
		if (want) {
			const t = this.since, clamp = (v, most) => Math.min(most, Math.max(0, v));
			this.since = 0;
			const shut = clamp(1 - (want[0] - PRESS.shut) / (PRESS.open - PRESS.shut), 1), need = press ? shut * clamp(-want[2] - PRESS.dead - thinner, PRESS.by) : 0;
			this.press += (need - this.press) * Math.min(1, t / (need > this.press ? PRESS.tau : PRESS.down));
			if (ho > FOLLOW.start) {
				const to = (now, v) => now + (v - now) * Math.min(1, t / (v > now ? FOLLOW.tau / share : FOLLOW.down));
				const apart = clamp((want[1] - ha) / share, FOLLOW.most), more = clamp((want[0] - ho) / share - this.apart, FOLLOW.thin);
				this.apart = to(this.apart, apart); this.more = to(this.more, more);
			} else if (want[0] < FOLLOW.start) { const k = Math.max(0, 1 - t / FOLLOW.down); this.apart *= k; this.more *= k; }
		}
		const roll = Math.min(PRESS.most, this.press * weight / PRESS.by);
		if (roll > 0.001) for (const i of this.rolls) out[i] = Math.min(1, out[i] + roll);
		let a = this.apart * share * weight;
		const t = this.more * share * weight;
		if (a > 0) {
			const add = (i, by) => { const d = Math.min(1 - out[i], by); out[i] += d; return d; };
			const u = Math.min(FOLLOW.upperMost, FOLLOW.upper * a / LIPS_BY.mouthUpperLipRaise[1]);
			for (const i of this.up) add(i, u);
			a -= u * LIPS_BY.mouthUpperLipRaise[1];
			a -= add(this.jaw, a / LIPS_BY.jawOpen[1]) * LIPS_BY.jawOpen[1];
			a -= add(this.ext, Math.max(0, jawExtreme(out[this.jaw]) - out[this.ext])) * LIPS_BY.jawOpenExtreme[1];
			if (a > 0) a -= add(this.ext, a / LIPS_BY.jawOpenExtreme[1]) * LIPS_BY.jawOpenExtreme[1];
			if (a > 0) for (const i of this.low) add(i, a / LIPS_BY.mouthLowerLipDepress[1]);
		}
		if (t > 0) {
			// (thinned whole, the lower lip loses FOLLOW.thinBy of its height; pulled down by FOLLOW.thinDown with it, its lower line stays where it is)
			const x = t / FOLLOW.thinBy;
			for (const i of this.thin) out[i] = Math.min(1, out[i] + x);
			for (const i of this.low) out[i] = Math.min(1, out[i] + FOLLOW.thinDown * x);
		}
	}
}

// ---------------------------------------------------------------------------------------------------------------------------
// Tongue out (ours: Epic's solver gives no tongue; Docs/CYCLE8_TONGUE.md). The worker runs the tongue's network on the mouth's picture on the
// head network's frames (15 a second): the probability that the tongue is out.
// No direction: no labelled data of more than one person to check it on. The probability is eased over the measurements (TONGUE.ema);
// the tongue shows once it holds over TONGUE.on for TONGUE.hold measurements and goes under TONGUE.off (0.3 and 0.165: on 66 clips of
// people in no training they show 0.14 % of the other frames, labels corrected by eye, and hardly anything changes between 0.2 and 0.4); the control eases in and out (TONGUE.tau seconds), out by TONGUE.out to 1 as the model is surer, and opens
// the mouth so that it shows: the lower lip pulled down by TONGUE.lip and the jaw opened to TONGUE.jaw at least (our characters' lips hide
// a tongue out with the jaw under about 0.3 when the lip stays: the renders' pose sheets; a jaw of 0.35 alone opened the mouth wider than a
// person's over a tongue on the lower lip, cycle 6 fix round 2). A face smaller than TONGUE.minEye (the eyes' outer corners apart, pixels)
// has none. Epic's solver reads a tongue over the lower lip as a jaw opened by 0.8 to 0.9 (the person's lips stay round the tongue, the
// mouth a third as open): with the tongue out the solver's jaw is taken down by TONGUE.jawCut of it (cycle 6 fix round 2)
const TONGUE = { on: 0.3, off: 0.165, hold: 2, ema: 0.5, minEye: 40, tau: 0.08, out: 0.7, jaw: 0.22, lip: 0.7, jawCut: 0.35 };
class Tongue {
	constructor() { this.reset(); }
	reset() { this.p = 0; this.s = -1; this.up = 0; this.on = false; this.value = 0; this.ud = 0; this.lr = 0; }
	/** A solved frame: the model's numbers (null on the frames without the head network), the face's size, the seconds since the last frame; the tongue out's value */
	update(t, eye, dt) {
		if (t) {
			const p = eye >= TONGUE.minEye ? t[0] : 0;
			this.p = p; this.ud = t[1] || 0; this.lr = t[2] || 0;
			this.s = this.s < 0 ? p : TONGUE.ema * p + (1 - TONGUE.ema) * this.s;
			this.up = this.s >= TONGUE.on ? this.up + 1 : 0;
			if (this.up >= TONGUE.hold) this.on = true;
			else if (this.s < TONGUE.off) this.on = false;
		}
		const sure = Math.min(1, Math.max(0, (this.s - TONGUE.on) / (1 - TONGUE.on)));
		const target = this.on ? TONGUE.out + (1 - TONGUE.out) * sure : 0;
		this.value += (target - this.value) * Math.min(1, dt / TONGUE.tau);
		return this.value;
	}
}

// ---------------------------------------------------------------------------------------------------------------------------
// The page: the camera, the files, the worker, and what the game reads (calibration, smoothing, the shared memory)

/** A file's bytes as they arrive, written straight into one buffer of its size (webcam_assets.json; a size that does not hold only costs a copy); progress: called with the bytes so far */
async function fetchBuffer(url, size, signal, progress) {
	const r = await fetch(url, { signal, cache: 'no-store' });
	if (!r.ok) throw new Error(url.split('/').pop() + ' ' + r.status);
	const reader = r.body.getReader();
	let out = new Uint8Array(size || 0), at = 0;
	for (;;) {
		const { done, value } = await reader.read();
		if (done) break;
		if (at + value.length > out.length) { const more = new Uint8Array(Math.max(at + value.length, 2 * out.length, 1 << 16)); more.set(out.subarray(0, at)); out = more; }
		out.set(value, at); at += value.length;
		progress(at);
	}
	return at === out.length ? out.buffer : out.buffer.slice(0, at);
}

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
	// the neutral face comes in over NEUTRAL_IN_MS from the one before it (neutralFrom; none: the controls as solved), not from one frame to the next
	const NEUTRAL_IN_MS = 300;
	let neutralFrom = null, neutralAt = 0;
	let neutral = null, calibrating = 0, calibSum = null, calibN = 0, calibTarget = 0, calibStart = 0;
	let lostSince = 0, last = null, smoothing = null, frameNo = 0, lastT = 0, lastFrameAt = 0, watchdog = 0;
	let seenEye = 0;   // the size of the last face found (the eyes' outer corners apart, pixels; 0: none yet)
	let browBoost = 1, browIdx = null;   // the Brow boost (setBrowBoost) and the indices of the controls it scales
	let abort = null, hiddenTimer = 0, preview = host.preview !== false, pv = null, cancelWait = null;
	let feeding = false;   // the camera's frames go to the solver (the files are there)
	// The solver outlives a Stop by KEEP_MS: the camera is let go at once, the worker waits with its networks made, and a start in that time needs no
	// file and no shader again. (?mwhcam_keep=<seconds>, a test; 0: it ends with the camera, as before)
	const keepMs = q.get('mwhcam_keep') !== null ? 1000 * Number(q.get('mwhcam_keep')) || 0 : KEEP_MS;
	let ready = false, keepTimer = 0;   // the worker has its networks; the wait to its end
	let back = 1;   // a face found again after its pose was let go: how far it has come in over what was shown (`hold`)
	// the controls of a frame: as solved, held for a lost face, as shown (the last shown is `last`); the files' sizes (webcam_assets.json)
	let raw = null, hold = null, shown = null, calIdx = null, cropWait = null, selfText = null, assetSizes = {};
	const tongue = new Tongue();
	let jawIdx = -1, extremeIdx = -1;   // CTRL_expressions_jawOpen, jawOpenExtreme among the raw controls (JAW_EXTREME)
	let tongueIdx = -1;   // CTRL_expressions_tongueOut among the raw controls
	let lowerLipIdx = [];   // CTRL_expressions_mouthLowerLipDepressL/R among them: pulled down with a tongue out (TONGUE.lip)
	let gate = null, otherFaces = 0, nonFinite = 0;   // how far the face is trusted (FaceGate); faces let go as another person's (the worker's count); solver values that were no number
	const gateOn = q.get('mwhcam_gate') !== '0';   // (?mwhcam_gate=0, a test: the face as the solver and Epic's smoothing give it, at any size)
	const extremeOn = q.get('mwhcam_extreme') !== '0';   // (?mwhcam_extreme=0, a test: no jaw extreme from the jaw, as before)
	const relaxOn = q.get('mwhcam_neutral') !== 'first';   // (?mwhcam_neutral=first, a test: the neutral face is the mean of the first second, as before)
	const followOn = q.get('mwhcam_follow') !== '0';   // (?mwhcam_follow=0, a test: the mouth as the solver opens it, as before)
	const pressOn = q.get('mwhcam_press') !== '0', puffOn = q.get('mwhcam_puff') !== '0';   // (0, tests: lips pressed, cheeks puffed as the solver gives them, as before)
	const freshOn = q.get('mwhcam_found') !== '0';   // (?mwhcam_found=0, a test: a face found again starts from the pose it was lost in, as before)
	let puffIdx = [];   // CTRL_expressions_mouthCheekBlowL/R
	let relaxed = null, follow = null, mouth = null, calibOwn = false, calibMouth = [0, 0, 0, 0, 0, 0], turns = [];   // (turns: the head's last two turns { cap, t }; mouth: the last head network frame's lines; calibOwn: the visitor's Capture)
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
	// a test (?mwhcam_script=<seed>[,<hold ms>]): mouth and tongue poses from a seeded sequence in place of the solver's, each held, written
	// as they are (no calibration, smoothing, gate or tongue check) and logged (SCRIPT lines: the pose's number, its start on the page's
	// clock, its values): our characters with known tongue controls, rendered for the tongue model's training (Docs/CYCLE6.md)
	const scriptQ = q.get('mwhcam_script');
	const script = scriptQ ? makeScript(scriptQ, say) : null;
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
				if (i >= 2) return fetchBuffer(host.base + n, sizes[n], b.abort.signal, (at) => {
					done[n] = at;
					if (body === b) mem().i32[bw(BW.percent)] = Math.min(99, Math.round(100 * Object.values(done).reduce((x, y) => x + y, 0) / total));
				});
				const r = await fetch(host.base + n, { signal: b.abort.signal, cache: 'no-store' });
				if (!r.ok) throw new Error(n + ' ' + r.status);
				return r.text();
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
		const turn = seenEye >= CLOSE_PX && !lostSince ? turnAt(m.cap) : null;
		f32.set(turn ? [1, ...turn] : [0, 0, 0, 0], bw(BW.turn));
		b.fps.push(now); while (b.fps.length > 30) b.fps.shift();
		f32[bw(BW.fps)] = b.fps.length > 1 ? 1000 * (b.fps.length - 1) / (now - b.fps[0]) : 0;
		f32[bw(BW.latency)] = performance.timeOrigin + now - m.cap;
		f32[bw(BW.poseMs)] = m.ms;
		i32[bw(BW.frames)] = ++b.frames;
		Atomics.add(i32, bw(BW.seq), 1);
		// (no body for half a second: the game eases the body back to its clip)
		bodySay(m.found || now - b.lastSeen < 500 ? BODY_STATE.Live : BODY_STATE.NoBody);
		if (trace) say('B', JSON.stringify({ turn: turn ? turn.map((v) => +v.toFixed(2)) : null, n: b.frames, seq: m.seq, t: Math.round(now * 10) / 10, cap: Math.round((m.cap - performance.timeOrigin) * 10) / 10, pose: +m.ms.toFixed(2),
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
		runId++;   // (this run is over: what its end sets off, as the downloads it aborts, is no second failure)
		say('ERROR', code, text);
		running = false;
		if (abort) { abort.abort(); abort = null; }
		release(code !== ERROR.Run && code !== ERROR.Assets);
		setState(STATE.Error, code);
	}

	/** The camera let go: its tracks end (its light goes out) */
	function closeCamera() {
		try { if (stream) stream.getTracks().forEach((t) => t.stop()); } catch (e) { /* stopped */ }
		stream = null;
		if (video) { const v = video; video = null; try { v.pause(); v.srcObject = null; v.remove(); } catch (e) { /* gone */ } }
	}

	/** The worker ends with everything in it: the networks, a run in flight, the frames it holds */
	function endWorker() {
		clearTimeout(keepTimer); keepTimer = 0;
		if (worker) { worker.terminate(); worker = null; }
		ready = false;
	}

	/** The worker has its networks and no camera: only its own end matters (a stream of the last camera that ends badly is no fault of the solver) */
	function idleWorker() {
		const w = worker;
		w.onmessage = (e) => { if (e.data.type === 'error' && !String(e.data.text).startsWith('frames:') && worker === w) endWorker(); };
		w.onerror = (e) => { e.preventDefault(); if (worker === w) endWorker(); };
	}

	/** keep: the solver may wait for the next start (it did not fail) */
	function release(keep) {
		feeding = false;
		closeCamera();
		if (keep && ready && keepMs > 0) {
			idleWorker();
			worker.postMessage({ type: 'pause' });
			clearTimeout(keepTimer);
			keepTimer = setTimeout(() => { if (!running) endWorker(); }, keepMs);
		} else endWorker();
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
		release(true);
		for (const w of [WORDS.confidence, WORDS.solveMs, WORDS.latencyMs, WORDS.fps, WORDS.grabMs]) putF(w, 0);
		put(WORDS.percent, 0); put(WORDS.calibration, 0);
		setState(STATE.Off, error || ERROR.None);
		put(WORDS.frame, 0);
		if (was) say('STOP', error === ERROR.Hidden ? 'the tab was hidden' : 'asked', 'camera tracks stopped:', tracks);
	}

	if (typeof document !== 'undefined') {
		// a hidden tab or a page being left must not keep the camera open (the camera's frames stall while the tab is hidden anyway)
		document.addEventListener('visibilitychange', () => { lastFrameAt = nowMs(); watchHidden(); });
		addEventListener('pagehide', () => { if (running) stopRun(); endWorker(); });
	}
	/** After HIDDEN_MS in a hidden tab a running webcam is turned off; one whose files still load only lets the camera go, and start() opens it again once the tab is back */
	function watchHidden() {
		clearTimeout(hiddenTimer);
		if (document.hidden && running) hiddenTimer = setTimeout(() => {
			if (!document.hidden || !running) return;
			if (feeding) stopRun(ERROR.Hidden); else closeCamera();
		}, HIDDEN_MS);
	}
	/** Resolves when the tab is seen again (a Stop meanwhile rejects) */
	const tabShown = () => new Promise((resolve, reject) => {
		const end = (then) => { document.removeEventListener('visibilitychange', look); cancelWait = null; then(); };
		const look = () => { if (!document.hidden) end(resolve); };
		document.addEventListener('visibilitychange', look);
		cancelWait = () => end(() => reject(STOPPED));
	});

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
		// ('no-store': the browser's HTTP cache keeps none of the 280 MB; the data worker holds them in memory, or in the data cache when the visitor chose to keep data)
		const text = async (name) => { const r = await fetch(base + name, { signal, cache: 'no-store' }); if (!r.ok) throw new Error(name + ' ' + r.status); return r; };
		const tables = await (await text('webcam_tables.json')).json();
		const assets = await (await text('webcam_assets.json')).json();
		alive();
		// the build of onnxruntime-web that suits the browser: with JSPI where the browser has it (a smaller file), else asyncify
		const jspi = typeof WebAssembly !== 'undefined' && typeof WebAssembly.Suspending === 'function';
		const lib = jspi ? 'ort.jspi.min.mjs' : 'ort.webgpu.min.mjs';
		const wasm = jspi ? 'ort-wasm-simd-threaded.jspi.wasm' : 'ort-wasm-simd-threaded.asyncify.wasm';
		const mjs = jspi ? 'ort-wasm-simd-threaded.jspi.mjs' : 'ort-wasm-simd-threaded.asyncify.mjs';
		const sizes = { ...assets.sizes };
		// (the tongue's network when the build has it. Tests: ?mwhcam_tongue=old takes cycle 7's, 0 leaves it out)
		const want = q.get('mwhcam_tongue'), has = (k) => TONGUE_NETS[k].files.every((n) => sizes[n]);
		const tongueKind = want === '0' ? '' : (want === 'old' ? ['old', 'net'] : ['net', 'old']).find(has) || '';
		if (tongueKind) { TONGUE.on = TONGUE_NETS[tongueKind].on; TONGUE.off = TONGUE_NETS[tongueKind].off; }
		// (said once a start: a build without its files has no tongue, or the other network than the one asked for, and nothing else would tell)
		say('TONGUE', tongueKind ? `${tongueKind} (${TONGUE_NETS[tongueKind].files.join(', ')}), on ${TONGUE.on} off ${TONGUE.off}` : 'none',
			want === 'old' && tongueKind !== 'old' ? 'OLD ASKED FOR, but this build has no TongueClip.onnx' : !tongueKind && want !== '0' ? 'webcam_assets.json lists no tongue network' : '');
		const models = ['HeadPoseTracker', 'GenericRigSolver', 'FaceDetector'], files = [...models.map((n) => n + '.onnx'), ...(tongueKind ? TONGUE_NETS[tongueKind].files : [])];
		const total = [...files, wasm].reduce((s, n) => s + (sizes[n] || 0), 0);
		const done = {};
		const report = () => put(WORDS.percent, Math.min(99, Math.round(100 * Object.values(done).reduce((a, b) => a + b, 0) / Math.max(1, total))));
		const fetchBytes = (name) => fetchBuffer(base + name, sizes[name], signal, (at) => { done[name] = at; if (id === runId) report(); });
		const fetchText = async (name) => (await text(name)).text();
		// every file is asked for at once (the models and the runtime are most of the time); a Stop aborts them all
		const pending = [...files.map((n) => fetchBytes(n)), fetchBytes(wasm), fetchText(lib), fetchText(mjs), fetchText('mwh-webcam.mjs')];
		for (const p of pending) p.catch(() => {});   // (a stop or a failure leaves the others' rejections unread)
		const got = await Promise.all(pending);
		alive();
		const nm = files.length;
		const init = { type: 'init', models: Object.fromEntries(files.map((n, i) => [models[i] || n, got[i]])), tongue: tongueKind, wasm: got[nm], lib: got[nm + 1], mjs: got[nm + 2], mirror, maxFps: host.maxFps || 30,
			// (tests: ?mwhcam_head=N runs the head network on every N-th frame, ?mwhcam_detect=1 the face detector on every frame)
			headEvery: Math.max(1, Number(q.get('mwhcam_head')) || HEAD_EVERY), forceDetect: q.get('mwhcam_detect') === '1' };
		// the worker is this same file, run as a module worker (from the bytes already fetched: it needs no fetch of its own)
		selfText = got[nm + 3];
		const self_ = URL.createObjectURL(new Blob([selfText], { type: 'text/javascript' }));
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
		T.fixedIdx = Object.entries(T.fixed).map(([name, v]) => [T.raw_names.indexOf(name), v]);
		assetSizes = assets.sizes || {};
		ready = true;
		idleWorker();
	}

	/** A run's own things, made anew (the files may be an earlier run's): the controls' names in the game's memory, the filters, the neutral face */
	function newRun() {
		put(WORDS.percent, 100);
		const names = T.raw_names.join('\n');
		const bytes = new TextEncoder().encode(names);
		mem().u8.set(bytes, box + NAMES_AT);
		put(WORDS.count, T.raw_names.length);
		Atomics.store(mem().i32, word(WORDS.namesLen), bytes.length);
		back = 1;
		smoothing = new Smoothing(T);
		gate = new FaceGate(T.raw_names.length);
		preIdx = PRE_NAMES.map((n) => T.raw_names.indexOf(n));
		raw = new Float32Array(T.raw_names.length);
		hold = new Float32Array(T.raw_names.length);
		shown = new Float32Array(T.raw_names.length);
		calIdx = T.calibration.map((nm) => T.raw_names.indexOf(nm));
		relaxed = new Relaxed(T.raw_names, calIdx); follow = new Follow(T.raw_names); mouth = null;
		puffIdx = ['L', 'R'].map((e) => T.raw_names.indexOf('CTRL_expressions_mouthCheekBlow' + e)).filter((i) => i >= 0);
		tongueIdx = T.raw_names.indexOf('CTRL_expressions_tongueOut');
		lowerLipIdx = ['CTRL_expressions_mouthLowerLipDepressL', 'CTRL_expressions_mouthLowerLipDepressR'].map(n => T.raw_names.indexOf(n)).filter(i => i >= 0);
		jawIdx = T.raw_names.indexOf('CTRL_expressions_jawOpen'); extremeIdx = T.raw_names.indexOf('CTRL_expressions_jawOpenExtreme');
		// the brow-raise controls the Brow boost scales (the solver's own output stays what Epic's gives at 1)
		browIdx = T.raw_names.map((n, i) => (/^CTRL_expressions_browRaise/.test(n) ? i : -1)).filter((i) => i >= 0);
	}

	/** The visitor's camera, into `stream` and a video off the screen; false when there is none to be had (the run failed, or was stopped meanwhile) */
	async function openCamera(id) {
		let got;
		try {
			got = await navigator.mediaDevices.getUserMedia({ video: { width: { ideal: 1280 }, height: { ideal: 720 }, frameRate: { ideal: 30 }, facingMode: 'user' }, audio: false });
		} catch (e) {
			const name = e && e.name;
			fail(id, name === 'NotAllowedError' || name === 'SecurityError' ? ERROR.Denied : name === 'NotFoundError' || name === 'OverconstrainedError' ? ERROR.NoCamera : ERROR.Busy, String(name));
			return false;
		}
		if (id !== runId) { got.getTracks().forEach((t) => t.stop()); return false; }   // stopped while the browser asked: the camera is let go at once
		stream = got;
		const v = video = document.createElement('video');
		v.muted = true; v.playsInline = true; v.setAttribute('aria-hidden', 'true');
		v.style.cssText = 'position:fixed;left:-9999px;top:0;width:2px;height:2px;opacity:0;pointer-events:none';
		document.body.appendChild(v);
		v.srcObject = stream;
		if (!ready) setState(STATE.Loading);
		watchHidden();
		try { await v.play(); } catch (e) { if (video === v) { fail(id, ERROR.Busy, 'the camera did not play: ' + e); return false; } }
		if (id !== runId) return false;
		if (video !== v) return true;   // (let go again: the tab was hidden meanwhile)
		const track = got.getVideoTracks()[0];
		say('CAMERA opened t=' + nowMs().toFixed(1), 'label=' + (track && track.label), 'settings=' + JSON.stringify(track && track.getSettings ? track.getSettings() : {}));
		// (a camera unplugged or taken away ends its track: the run fails with its own reason; tracks we stop send no such event)
		if (track) track.addEventListener('ended', () => fail(id, ERROR.Lost, 'the camera track ended'));
		return true;
	}

	/** The camera's frames to the worker: Chrome hands the track's frame stream over whole (no work here per frame); elsewhere a picture per camera frame */
	function feedFrames(id) {
		const track = stream.getVideoTracks()[0];
		feeding = true;
		worker.postMessage({ type: 'run', run: id, mirror, maxFps: host.maxFps || 30 });   // (a worker kept from an earlier run forgets that one's face)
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

	/** The head's turn at a time (the page's epoch ms, as the frames' cap) over the relaxed face's, between the last two the face's network saw; null: not seen lately */
	function turnAt(cap) {
		const b = turns[turns.length - 1], a = turns.length > 1 ? turns[0] : b;
		if (!b || !running || !neutral || !relaxed || Math.abs(cap - b.cap) > TURN_FRESH_MS) return null;
		const k = b.cap > a.cap && b.cap - a.cap < TURN_FRESH_MS ? Math.min(1, Math.max(0, (cap - a.cap) / (b.cap - a.cap))) : 1;
		return b.t.map((v, i) => a.t[i] + (v - a.t[i]) * k - relaxed.turn[i]);
	}

	function beginCalibration(ms, own) {
		tongue.reset();
		calibOwn = !!own; calibMouth = [0, 0, 0, 0, 0, 0];
		if (!own && relaxed) relaxed.reset();
		calibrating = 1; calibSum = new Float32Array(T.raw_names.length); calibN = 0; calibTarget = ms; calibStart = 0;
	}

	/** A frame the worker solved: the GUI controls to the rig's, the neutral face, the smoothing, then the shared memory */
	function onFrame(id, m) {
		if (!running || id !== runId || (m.run && m.run !== id)) return;   // stopped meanwhile, or a frame of the run before: nothing of it is written
		const got = nowMs();
		lastFrameAt = got;
		const start = m.start - performance.timeOrigin, cap = m.cap - performance.timeOrigin;
		const dt = lastT ? Math.min(0.25, (start - lastT) / 1000) : 1 / 30;
		lastT = start;
		if (m.other) otherFaces = m.other;
		if (m.lost && script && T) {
			// (the test's poses go on while the camera's face is missed: what is written is the pose logged)
			const gui = Float32Array.from(T.gui_defaults);
			script.next(T, gui, start); guiToRaw(T, gui, raw);
			for (let i = 0; i < raw.length; i++) shown[i] = Math.min(1, Math.max(0, raw[i]));
			last = shown;
			write(shown, { score: m.score, solveMs: m.timing.total, latency: nowMs() - cap, fps: windowFps(nowMs()), grab: m.timing.grab });
			return;
		}
		if (m.lost) {
			// no face: hold the last pose for half a second, then ease to the neutral face in half a second
			if (!lostSince) lostSince = start;
			const gone = (start - lostSince) / 1000;
			const held = gone < 0.5;   // (missed for less than the hold, as a far face often is for a frame: the pose and the state stay)
			const w = holdAt(gone);
			if (last) { for (let i = 0; i < last.length; i++) hold[i] = last[i] * w; write(hold, { score: m.score, solveMs: m.timing.total, latency: nowMs() - cap, fps: held ? windowFps(nowMs()) : 0, grab: m.timing.grab }); }
			// a face missed for longer is said lost; one last seen in the far range (under CLOSE_PX, where the gate starts to doubt it) most
			// likely for its size: the visitor is told so ("move closer", or with the body tracked that the face is too small at this
			// distance), not to face the camera
			if (!held) setState(seenEye > 0 && seenEye < CLOSE_PX ? STATE.TooFar : STATE.NoFace);
			return;
		}
		if (lostSince) {
			gate.reset(false);
			// (a face found again after its pose was let go starts from what it does now, not from what it did before, and comes in over what is shown;
			// one missed for less than the hold goes on from the pose held)
			if (freshOn && last && holdAt((start - lostSince) / 1000) < 1) { smoothing.reset(); follow.reset(); tongue.reset(); mouth = null; back = 0; }
		}
		lostSince = 0;
		seenEye = m.eye || 0;
		if (script) {
			script.next(T, m.gui, start);
			guiToRaw(T, m.gui, raw);
			for (let i = 0; i < raw.length; i++) shown[i] = Math.min(1, Math.max(0, raw[i]));
			last = shown;
			write(shown, { score: m.score, solveMs: m.timing.total, latency: nowMs() - cap, fps: windowFps(nowMs()), grab: m.timing.grab });
			setState(STATE.Live);
			return;
		}
		if (stress) stress.next(m.gui, start);
		// (a value the 16-bit networks did not give as a number is the control's rest: a NaN would pass every clamp below as itself)
		for (let i = 0; i < m.gui.length; i++) if (!Number.isFinite(m.gui[i])) { m.gui[i] = T.gui_defaults[i] || 0; nonFinite++; }
		guiToRaw(T, m.gui, raw);
		if (m.mouth) mouth = m.mouth;
		if (m.turn) { turns.push({ cap: m.cap, t: m.turn }); if (turns.length > 2) turns.shift(); }
		// neutral calibration: the mean of the first frames the face is seen (the visitor holds a relaxed face), or on request
		if (calibrating) {
			if (!calibStart) calibStart = start;
			for (let i = 0; i < raw.length; i++) calibSum[i] += raw[i];
			calibN++;
			if (m.mouth) { calibMouth[0] += m.mouth[0]; calibMouth[1] += m.mouth[1]; calibMouth[2]++; if (m.turn) for (let i = 0; i < 3; i++) calibMouth[3 + i] += m.turn[i]; }
			put(WORDS.calibration, Math.min(100, Math.round(100 * (start - calibStart) / calibTarget)));
			if (start - calibStart >= calibTarget && calibN >= 5) {
				neutralFrom = neutral; neutralAt = start;
				neutral = calibSum.map((v) => v / calibN); calibrating = 0; put(WORDS.calibration, 100);
				if (calibOwn || !relaxOn) relaxed.keep(neutral, calibMouth[2] ? [calibMouth[0] / calibMouth[2], calibMouth[1] / calibMouth[2]] : null, calibMouth[2] ? calibMouth.slice(3).map((v) => v / calibMouth[2]) : null);
				say('NEUTRAL captured from', calibN, 'frames');
			}
		}
		if (relaxOn && (neutral || calibrating) && !(calibrating && calibOwn)) {
			relaxed.step(raw, mouth, turns.length ? turns[turns.length - 1].t : null, dt, !!calibrating);
			if (relaxed.face) neutral = relaxed.face;
		}
		if (neutral) {
			const inW = Math.min(1, (start - neutralAt) / NEUTRAL_IN_MS);
			for (const i of calIdx) {
				const from = neutralFrom ? neutralFrom[i] : 0, nv = from + (neutral[i] - from) * inW;
				if (nv < 1) raw[i] = (raw[i] - nv) / (1 - nv * 1.0);
			}
		}
		smoothing.process(raw, dt);
		if (trace) for (let k = 0; k < preIdx.length; k++) pre[k] = preIdx[k] >= 0 ? Math.min(1, Math.max(0, raw[preIdx[k]])) : 0;   // (the trace: a few controls before the gate)
		if (!stress && gateOn) gate.process(raw, m.eye || 0, m.score, dt);
		const out = shown;   // (written over the last frame's, which `last` held: this one replaces it)
		for (let i = 0; i < raw.length; i++) out[i] = Math.min(1, Math.max(0, raw[i]));
		// (the jaw opened wide opens its extreme too: Epic's realtime solver never gives CTRL_expressions_jawOpenExtreme, which Epic's own Face ROM
		// sets with every jaw opened past 0.8; without it a wide-open mouth stops short, the lower lip highest: Docs/CYCLE6.md)
		if (extremeOn && jawIdx >= 0 && extremeIdx >= 0) out[extremeIdx] = Math.max(out[extremeIdx], jawExtreme(out[jawIdx]));
		if (puffOn && !stress) for (const i of puffIdx) out[i] = Math.max(out[i], Math.min(1, PUFF.gain * (out[i] - PUFF.from)));
		// (the mouth as far open as the person's; none while the tongue is out, whose lips are set below, nor for a face too small to measure)
		if (followOn && !stress && neutral && jawIdx >= 0 && extremeIdx >= 0) {
			const w = Math.min(1, Math.max(0, ((m.eye || 0) - CLOSE_PX) / (FOLLOW.minEye - CLOSE_PX))) * (1 - Math.min(1, tongue.value / TONGUE.out));
			follow.step(out, m.mouth ? [m.mouth[0] - relaxed.rest[0], m.mouth[1] - relaxed.rest[1], m.mouth[1] - relaxed.rest[2]] : null, dt, w, pressOn);
		}
		// (the tongue model's: Epic's solver gives the tongue nothing; a far face's weight as the gate's)
		if (tongueIdx >= 0) {
			out[tongueIdx] = tongue.update(m.tongue || null, m.eye || 0, dt) * (stress || !gateOn ? 1 : Math.min(1, gate.w));
			// (the rig's lips stay shut over a tongue out while the jaw is nearly closed, as Epic's solver gives a tongue over the lower lip:
			// the jaw opens at least TONGUE.jaw with it, so that the tongue shows)
			const shown = Math.min(1, out[tongueIdx] / TONGUE.out);
			if (jawIdx >= 0) out[jawIdx] = Math.max(out[jawIdx] * (1 - TONGUE.jawCut * shown), TONGUE.jaw * shown);
			for (const i of lowerLipIdx) out[i] = Math.max(out[i], TONGUE.lip * shown);
		}
		if (back < 1) {
			back = Math.min(1, back + GATE.fadePerS * dt);
			for (let i = 0; i < out.length; i++) out[i] = hold[i] + (out[i] - hold[i]) * back;
		}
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
				score: +m.score.toFixed(3), far: m.far, eye: +(m.eye || 0).toFixed(4), gw: +gate.w.toFixed(3), gk: +gate.k.toFixed(3), other: otherFaces, nan: nonFinite, pre: Array.from(pre, (v) => +v.toFixed(3)), tg: [+tongue.p.toFixed(3), +tongue.s.toFixed(3), +tongue.value.toFixed(3), +tongue.ud.toFixed(3), +tongue.lr.toFixed(3)], nk: [relaxed.taken, +Math.min(999, relaxed.cost).toFixed(2)], tu: m.turn ? m.turn.map((v) => +v.toFixed(2)) : null, mo: mouth ? [+mouth[0].toFixed(4), +mouth[1].toFixed(4)] : null, fo: [+follow.apart.toFixed(3), +follow.more.toFixed(3), +follow.press.toFixed(3)], tms: m.timing.tongue === undefined ? null : +m.timing.tongue.toFixed(3), calib: !!calibrating, c: Array.from(mem().f32.subarray(word(WORDS.values), word(WORDS.values) + out.length), (v) => +v.toFixed(3)), brow: browBoost }));
		}
	}

	return {
		/** Turns the webcam on: the permission prompt, the files, the networks; resolves when the first frame is being solved */
		async start() {
			if (running) return;
			running = true; const id = ++runId;
			abort = new AbortController();
			last = null; lostSince = 0; seenEye = 0; frameNo = 0; lastT = 0; neutral = null; neutralFrom = null; calibrating = 0; turns.length = 0; fpsWindow.length = 0; otherFaces = 0; nonFinite = 0; if (gate) gate.reset(true);
			clearTimeout(keepTimer); keepTimer = 0;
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
			// the camera next (its prompt is the visitor's answer); the files after it, so a refusal costs nothing. (With the solver kept from the last run there is nothing to load)
			if (!await openCamera(id)) return;
			const kept = ready;
			if (!ready) {
				try { await loadAssets(id, abort.signal); } catch (e) { if (id !== runId) return; return fail(id, ERROR.Assets, String(e && e.stack || e)); }
				if (id !== runId) return;
			}
			// (the tab hidden meanwhile: the camera is let go, and opened when the visitor is back)
			while (!stream || document.hidden) {
				closeCamera();
				if (document.hidden) { say('LOADED, waits for the tab'); try { await tabShown(); } catch (e) { return; } }
				setState(STATE.Asking);
				if (!await openCamera(id)) return;
			}
			if (!ready) return fail(id, ERROR.Run, 'the solver kept from the last run ended');
			newRun();
			worker.onmessage = (e) => {
				if (e.data.type === 'frame') onFrame(id, e.data);
				else if (e.data.type === 'error') fail(id, ERROR.Run, e.data.text);
				else if (e.data.type === 'crop' && cropWait) { cropWait(Object.assign(e.data.data, { map: e.data.map, logit: e.data.logit })); cropWait = null; }
			};
			worker.onerror = (e) => { e.preventDefault(); fail(id, ERROR.Run, 'worker: ' + e.message); };
			const how = feedFrames(id);
			if (bodyOn) startBody(id);
			say('READY', 'adapter', JSON.stringify({ v: adapter.info && adapter.info.vendor, a: adapter.info && adapter.info.architecture }), 'video', video.videoWidth + 'x' + video.videoHeight, 'frames', how, kept ? 'solver kept' : 'solver loaded');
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
		captureNeutral() { if (feeding && !calibrating) { beginCalibration(host.calibrationMs || 1000, true); setState(STATE.Calibrating); } },
		/** The picture flipped or not (the worker starts the next head crop from the flipped landmarks: the face detector does not run again) */
		setMirror(on) {
			on = !!on;
			if (on === mirror) return;
			mirror = on;
			// (the relaxed face's turn is the picture's: flipped with it; the turns seen before are the other picture's)
			turns.length = 0;
			if (relaxed) for (const v of [relaxed.turn, relaxed.turnTo]) { v[0] = -v[0]; v[2] = -v[2]; }
			if (relaxed) for (const f of relaxed.buf) { f.turn0 = -f.turn0; f.turn2 = -f.turn2; }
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
		setBody(on) { on = !!on; if (on === bodyOn) return; bodyOn = on; if (!on) stopBody(); else if (feeding) startBody(runId); updatePreview(); faceRate(); },
		/** A test: the hands' last picture (an ImageBitmap, 512 x 256: the left hand on the left), null without the body's trackers */
		debugBodyCrop() { return body && body.workers[0] ? new Promise((r) => { body.cropWait = r; body.workers[0].postMessage({ type: 'crop' }); }) : Promise.resolve(null); },
		bodyStatus() { const m = mem(); return { state: Atomics.load(m.i32, bw(BW.state)), error: m.i32[bw(BW.error)], frames: m.i32[bw(BW.frames)], fps: m.f32[bw(BW.fps)] }; },
		/** A test: the solver's last input crop (planar RGB, 256 x 512, the network's scale) */
		debugCrop(kind) { return worker ? new Promise((r) => { cropWait = r; worker.postMessage({ type: 'crop', kind }); }) : Promise.resolve(null); },
	};
}
