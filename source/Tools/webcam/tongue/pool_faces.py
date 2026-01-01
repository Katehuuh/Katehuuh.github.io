"""Every large face of the pool's images: Epic's detector and head network, the mouth's square (geom.py). Resumable by shard.
python -I pool_faces.py <worker> <workers>   -> W/pool/faces/<shard>.npz"""
import sys as _s, pathlib as _p; _s.path.insert(0, str(_p.Path(__file__).resolve().parent)); from paths import *
import sys, os, time, json, re
from pathlib import Path
os.environ['OMP_NUM_THREADS'] = '1'
import numpy as np, cv2, onnxruntime as ort
sys.path.insert(0, str(Path(__file__).parent)); sys.path.insert(0, str(WEBCAM))
from geom import *
from face_offline import bbox_tf, points_tf, nms
cv2.setNumThreads(1)
W = WORK; M = str(NETS)
k, n = int(sys.argv[1]), int(sys.argv[2]); OUT = W / 'pool' / 'faces'; OUT.mkdir(exist_ok=True)
so = ort.SessionOptions(); so.log_severity_level = 3; so.intra_op_num_threads = 1; so.inter_op_num_threads = 1
wait_ram()
det = ort.InferenceSession(M + '/FaceDetector.onnx', so, providers=['CPUExecutionProvider']); names = [x.name for x in det.get_outputs()]
head = ort.InferenceSession(M + '/HeadPoseTracker.onnx', so, providers=['CPUExecutionProvider'])
S2 = 2 ** 0.5
def warp(img, m, s, isdet):
    A = np.array(m, np.float64).reshape(2, 3)
    v = cv2.warpAffine(img, A, (s, s), flags=cv2.INTER_LINEAR | cv2.WARP_INVERSE_MAP, borderMode=cv2.BORDER_CONSTANT).astype(np.float32)
    v = (v - 127) / 128 if isdet else (v / 255 - 0.5) * S2
    return np.ascontiguousarray(v.transpose(2, 0, 1)[None])
KEEP = np.r_[835:954, 980:1230]
def faces(img):
    h, w = img.shape[:2]
    d = dict(zip(names, det.run(None, {'input': warp(img, bbox_tf([0, 0, 1, 1], w, h, 300, 'detector'), 300, True)})))
    for f in sorted(nms(d['output'][0], d['865'][0]), key=lambda t: -(t[3] - t[1]) * (t[4] - t[2]))[:3]:
        s, x1, y1, x2, y2 = f
        if max((x2 - x1) * w, (y2 - y1) * h) < 50: continue
        y1 -= 0.33 * (y2 - y1); m = bbox_tf([x1, y1, x2, y2], w, h, 256, 'sparse'); lm = None
        for _ in range(2):
            r = head.run(['landmarks', 'score'], {'input': warp(img, m, 256, False)}); sc = float(np.ravel(r[1])[0]); l = r[0][0].astype(np.float64)
            if sc <= 0.5: lm = None; break
            px, py = (l[:, 0] + 0.5) * 256, (l[:, 1] + 0.5) * 256
            lm = np.stack([m[0] * px + m[1] * py + m[2], m[3] * px + m[4] * py + m[5]], 1); m = points_tf(lm, 256, 256)
        if lm is not None and unit(lm) >= 45: yield lm, sc
if __name__ == '__main__':
    ids = list(json.load(open(W / 'pool' / 'list.json'))); first, last = int(sys.argv[3]), int(sys.argv[4]); lg = W / 'pool' / sys.argv[5]
    parts = [ids[i:i + 1000] for i in range(0, len(ids), 1000)]; t0 = time.time(); tot = done = 0
    for p, part in enumerate(parts):
        if p % n != k or p < first or p > last or (OUT / f'{p:03}.npz').exists(): continue
        # (wait for the download of this part)
        while True:
            q = lg.read_text() if lg.exists() else ''; m = re.findall(r'^(\d+) of', q, re.M)
            if 'done' in q or (m and int(m[-1]) >= (p + 1) * 1000 + 200): break
            time.sleep(5)
        C, LM, ID, SC, UU = [], [], [], [], []
        for q_, i in enumerate(part):
            if q_ % 40 == 0: wait_ram()
            f = W / 'pool' / 'img' / i[:2] / f'{i}.jpg'
            img = cv2.imdecode(np.fromfile(f, np.uint8), cv2.IMREAD_COLOR) if f.exists() else None
            if img is None: continue
            img = img[:, :, ::-1].copy(); done += 1
            for lm, sc in faces(img):
                u = unit(lm); C.append(cut(img, lm, WIDE * u, STORE)); LM.append(lm[KEEP].astype(np.float32)); ID.append(i); SC.append(sc); UU.append(u)
        np.savez(OUT / f'{p:03}.tmp.npz', crop=np.array(C, np.uint8), lm=np.array(LM), id=np.array(ID), score=np.array(SC, np.float32), U=np.array(UU, np.float32))
        os.replace(OUT / f'{p:03}.tmp.npz', OUT / f'{p:03}.npz'); tot += len(C)
        print(f'part {p}: {len(C)} faces; {done} images {tot} faces {time.time() - t0:.0f} s', flush=True)
    print('done', flush=True)
