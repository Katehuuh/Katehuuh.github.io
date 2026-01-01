"""The shipped files on the CPU, and the network's picture made as in the training: what mk_people_y4m.py and page_check.py compare the page with."""
import sys as _s, pathlib as _p; _s.path.insert(0, str(_p.Path(__file__).resolve().parent)); from paths import *
import sys, math, shutil, tempfile, numpy as np, cv2
sys.path.insert(1, str(WEBCAM)); import tongue_net; from geom import square, unit, LIP0, LIP1
SIDE, SIZE = 1.25, 224      # (tlib.py's, without torch)

class Net:
    """TongueNet.onnx with the .q8 weights made float16 as the module makes them; a 224 x 224 x 3 picture (0..255, RGB) -> the logit"""
    def __init__(self, folder):
        import onnxruntime as ort
        so = ort.SessionOptions(); so.log_severity_level = 3; so.intra_op_num_threads = 4; folder = _p.Path(folder); (WORK / 'tmp').mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=WORK / 'tmp') as t:
            t = _p.Path(t); (t / tongue_net.Q8).write_bytes(tongue_net.weights(folder / tongue_net.Q8)); shutil.copyfile(folder / tongue_net.GRAPH, t / tongue_net.GRAPH)
            self.s = ort.InferenceSession(str(t / tongue_net.GRAPH), so, providers=['CPUExecutionProvider'])
    def __call__(self, x): return float(self.s.run(None, {'picture': ((x.astype(np.float32) / 255 - 0.5) * math.sqrt(2)).transpose(2, 0, 1)[None]})[0].ravel()[0])

def by_map(rgb, m, size=SIZE, grid=144):
    """the picture a map of the module's (its grid's pixels -> the frame's) stands for, made with OpenCV: 2 x 2 samples a grid pixel, their mean in whole levels, then bilinear to the network's size"""
    a, b, c, d, e, f = m[:6]; A = np.array([[a / 2, b / 2, c + (a + b) / 4], [d / 2, e / 2, f + (d + e) / 4]]); x = cv2.warpAffine(rgb, A, (2 * grid, 2 * grid), flags=cv2.INTER_LINEAR | cv2.WARP_INVERSE_MAP, borderMode=cv2.BORDER_CONSTANT)
    return cv2.resize(np.round(cv2.resize(x.astype(np.float32), (grid, grid), interpolation=cv2.INTER_AREA)), (size, size), interpolation=cv2.INTER_LINEAR)

def map_of(lm, side=SIDE, turn=0.0, shift=(0.0, 0.0), grid=144):
    """the map the module should make of these landmarks (geom.square's), or one that is wrong on purpose"""
    u = unit(lm); A = square(lm, side * u, grid); r = math.radians(turn); A[:, :2] = np.array([[math.cos(r), -math.sin(r)], [math.sin(r), math.cos(r)]]) @ A[:, :2]
    c = lm[LIP0:LIP1].astype(np.float64).mean(0) + np.array(shift) * u; A[:, 2] = c - A[:, :2] @ np.array([grid / 2, grid / 2]); return A.ravel()

def camera_picture(raw):
    """a 4:2:0 frame of the clip as Chrome shows it to the page: BT.601, limited range, the colour interpolated between its samples (cv2.cvtColor repeats them: single pixels up to 22 levels off)"""
    h, w = raw.shape[0] * 2 // 3, raw.shape[1]; y = 1.164383 * (raw[:h].astype(np.float32) - 16); u, v = (cv2.resize(c, (w, h), interpolation=cv2.INTER_LINEAR) - 128 for c in raw[h:].reshape(2, h // 2, w // 2).astype(np.float32))
    return np.clip(np.round(np.stack([y + 1.596027 * v, y - 0.391762 * u - 0.812968 * v, y + 2.017232 * u], 2)), 0, 255).astype(np.uint8)

def clip_pictures(path, each=60, w=640, h=480):
    """a y4m clip's pictures (one of every `each` equal frames), as camera_picture gives them"""
    n = w * h * 3 // 2
    with open(path, 'rb') as f:
        at = len(f.readline()); count = (_p.Path(path).stat().st_size - at) // (each * (6 + n)); out = []
        for i in range(count): f.seek(at + i * each * (6 + n) + 6); out.append(camera_picture(np.frombuffer(f.read(n), np.uint8).reshape(h * 3 // 2, w)))
    return np.stack(out)
