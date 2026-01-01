"""The largest face of every picture in a folder -> a shard in the pool's format (crop, lm, id = file stem, score, U).
python -I faces_dir.py <folder> <out npz> [gpu] [all]   (all = up to three faces a picture)"""
import sys as _s, pathlib as _p; _s.path.insert(0, str(_p.Path(__file__).resolve().parent)); from paths import *
import sys, os; from pathlib import Path; W = WORK; GPU = 'gpu' in sys.argv[3:]
if GPU: sys.path.insert(0, str(W / 'ortgpu')); import torch
sys.path.insert(1, str(W / 'scripts')); sys.path.insert(2, str(WEBCAM))
import time, numpy as np, cv2, onnxruntime as ort; from concurrent.futures import ThreadPoolExecutor
from geom import *; from face_offline import bbox_tf, points_tf, nms
T0 = time.time(); M = str(NETS); cv2.setNumThreads(1); KEEP = np.r_[835:954, 980:1230]; so = ort.SessionOptions(); so.log_severity_level = 3; so.intra_op_num_threads = 3
if not GPU: wait_ram()
pv = [('CUDAExecutionProvider', dict(gpu_mem_limit=6 << 30, arena_extend_strategy='kSameAsRequested'))] if GPU else ['CPUExecutionProvider']
det = ort.InferenceSession(M + '/FaceDetector.onnx', so, providers=pv); names = [x.name for x in det.get_outputs()]; head = ort.InferenceSession(M + '/HeadPoseTracker.onnx', so, providers=pv); print('provider', head.get_providers()[0], flush=True)
def warp(img, m, s, isdet):
    v = cv2.warpAffine(img, np.array(m, np.float64).reshape(2, 3), (s, s), flags=cv2.INTER_LINEAR | cv2.WARP_INVERSE_MAP, borderMode=cv2.BORDER_CONSTANT).astype(np.float32)
    v = (v - 127) / 128 if isdet else (v / 255 - 0.5) * 2 ** 0.5
    return np.ascontiguousarray(v.transpose(2, 0, 1)[None])
def faces(img):
    h, w = img.shape[:2]; d = dict(zip(names, det.run(None, {'input': warp(img, bbox_tf([0, 0, 1, 1], w, h, 300, 'detector'), 300, True)})))
    for f in sorted(nms(d['output'][0], d['865'][0]), key=lambda t: -(t[3] - t[1]) * (t[4] - t[2]))[:3 if 'all' in sys.argv[3:] else 1]:
        s, x1, y1, x2, y2 = f
        if max((x2 - x1) * w, (y2 - y1) * h) < 50: continue
        y1 -= 0.33 * (y2 - y1); m = bbox_tf([x1, y1, x2, y2], w, h, 256, 'sparse'); lm = None
        for _ in range(2):
            r = head.run(['landmarks', 'score'], {'input': warp(img, m, 256, False)}); sc = float(np.ravel(r[1])[0]); l = r[0][0].astype(np.float64)
            if sc <= 0.5: lm = None; break
            px, py = (l[:, 0] + 0.5) * 256, (l[:, 1] + 0.5) * 256; lm = np.stack([m[0] * px + m[1] * py + m[2], m[3] * px + m[4] * py + m[5]], 1); m = points_tf(lm, 256, 256)
        if lm is not None and unit(lm) >= 45: yield lm, sc
def one(f):
    img = cv2.imdecode(np.fromfile(f, np.uint8), cv2.IMREAD_COLOR)
    if img is None: return []
    if max(img.shape[:2]) > 1600: k = 1600 / max(img.shape[:2]); img = cv2.resize(img, None, fx=k, fy=k, interpolation=cv2.INTER_AREA)
    img = img[:, :, ::-1].copy(); return [(cut(img, lm, WIDE * unit(lm), STORE), lm[KEEP].astype(np.float32), f.stem, sc, unit(lm)) for lm, sc in faces(img)]
P = sorted(p for p in Path(sys.argv[1]).rglob('*') if p.suffix.lower() in ('.png', '.jpg', '.jpeg'))
with ThreadPoolExecutor(4 if GPU else 1) as ex: R = list(ex.map(one, P))
F = [f for r in R for f in r]; np.savez(sys.argv[2], crop=np.array([f[0] for f in F], np.uint8).reshape(-1, STORE, STORE, 3), lm=np.array([f[1] for f in F], np.float32), id=np.array([f[2] for f in F]), score=np.array([f[3] for f in F], np.float32), U=np.array([f[4] for f in F], np.float32))
print(len(P), 'pictures', len(F), 'faces', sum(not r for r in R), 'without', f'{time.time() - T0:.0f} s', flush=True)
