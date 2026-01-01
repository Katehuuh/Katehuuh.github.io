"""The webcam module's face finding offline (Web/mwh-webcam.mjs: Epic's detector, head network and crops, step for step) on a video, with
CPU onnxruntime (a Python with onnxruntime and numpy; ffmpeg on the path). Writes <out>.npz: per frame the 1573 landmarks in picture
pixels (nan when lost), the score, the frame numbers and the size. Docs/CYCLE4.md, Face details.
  python -I Tools/webcam/face_offline.py <Content/MwhWebcam> <video> <out.npz> [--max N] [--every K] [--seed x1 y1 x2 y2]"""
import argparse, subprocess, json, math
import numpy as np
import onnxruntime as ort

def bbox_tf(b, w, h, size, kind):
    X, Y, W, H = b[0] * w, b[1] * h, (b[2] - b[0]) * w, (b[3] - b[1]) * h
    cx, cy = X + 0.5 * W, Y + 0.5 * H
    if kind == 'detector': sx, sy = W, H
    else: sx = math.sqrt(W * W + H * H) * 256 / 192; sy = sx
    return [sx / size, 0, cx - 0.5 * sx, 0, sy / size, cy - 0.5 * sy]

def points_tf(pts, sw, sh):
    p1, p2 = pts[838 + 56], pts[838 + 86]
    ang = math.atan2(p2[1] - p1[1], p2[0] - p1[0]); ca, sa = math.cos(-ang), math.sin(-ang)
    x = pts[:, 0] * ca - pts[:, 1] * sa; y = pts[:, 0] * sa + pts[:, 1] * ca
    cx, cy = (x.min() + x.max()) / 2, (y.min() + y.max()) / 2
    W, H = x.max() - x.min(), y.max() - y.min()
    sc = sw / (math.sqrt(W * W + H * H) * 256 / 192)
    tx, ty = sw / 2 - sc * cx, sh / 2 - sc * cy
    c2, s2 = math.cos(ang) / sc, math.sin(ang) / sc
    return [c2, -s2, -(c2 * tx - s2 * ty), s2, c2, -(s2 * tx + c2 * ty)]

def warp(img, m, tw, th, det):
    h, w = img.shape[:2]
    c, r = np.meshgrid(np.arange(tw, dtype=np.float64), np.arange(th, dtype=np.float64))
    X = m[0] * c + m[1] * r + m[2]; Y = m[3] * c + m[4] * r + m[5]
    x1, x2, y1, y2 = np.floor(X), np.ceil(X), np.floor(Y), np.ceil(Y)
    ok = (x1 >= 0) & (x2 < w) & (y1 >= 0) & (y2 < h)
    xi1, xi2 = np.clip(x1, 0, w - 1).astype(int), np.clip(x2, 0, w - 1).astype(int)
    yi1, yi2 = np.clip(y1, 0, h - 1).astype(int), np.clip(y2, 0, h - 1).astype(int)
    wx1 = (x2 - X)[..., None]; wx2 = 1 - wx1; wy1 = (y2 - Y)[..., None]; wy2 = 1 - wy1
    f = img.astype(np.float64)
    s = np.floor(wx1 * wy1 * f[yi1, xi1] + wx2 * wy1 * f[yi1, xi2] + wx1 * wy2 * f[yi2, xi1] + wx2 * wy2 * f[yi2, xi2])
    v = (s - 127) / 128 if det else (s / 255 - 0.5) * math.sqrt(2)
    v[~ok] = -127 / 128 if det else -0.5 * math.sqrt(2)
    return np.ascontiguousarray(v.transpose(2, 0, 1)[None].astype(np.float32))

def nms(scores, boxes, iou_max=0.45, pmin=0.3):
    idx = np.where(scores[:, 1] > pmin)[0]
    L = sorted([(scores[i, 1], *boxes[i]) for i in idx], key=lambda t: -t[0])
    out = []
    for b in L:
        keep = True
        for a in out:
            w = max(0, min(a[3], b[3]) - max(a[1], b[1]) + 0.01); h = max(0, min(a[4], b[4]) - max(a[2], b[2]) + 0.01)
            ar = (a[3] - a[1]) * (a[4] - a[2]); br = (b[3] - b[1]) * (b[4] - b[2])
            if w * h / (ar + br - w * h) > iou_max: keep = False; break
        if keep: out.append(b)
    return out

def frames(path, maxn):
    p = subprocess.run(['ffprobe', '-v', 'error', '-select_streams', 'v:0', '-show_entries', 'stream=width,height', '-of', 'json', path], capture_output=True, text=True)
    s = json.loads(p.stdout)['streams'][0]; w, h = s['width'], s['height']
    proc = subprocess.Popen(['ffmpeg', '-v', 'error', '-i', path, '-f', 'rawvideo', '-pix_fmt', 'rgb24', '-'], stdout=subprocess.PIPE)
    n = 0
    while maxn <= 0 or n < maxn:
        b = proc.stdout.read(w * h * 3)
        if len(b) < w * h * 3: break
        yield np.frombuffer(b, np.uint8).reshape(h, w, 3); n += 1
    proc.kill()

def main():
    ap = argparse.ArgumentParser(); ap.add_argument('models'); ap.add_argument('video'); ap.add_argument('out')
    ap.add_argument('--max', type=int, default=0); ap.add_argument('--every', type=int, default=1)
    ap.add_argument('--seed', type=float, nargs=4, default=None, help='a face box in pixels (x1 y1 x2 y2) tried before the detector while no face is tracked')
    a = ap.parse_args()
    so = ort.SessionOptions(); so.log_severity_level = 3
    det = ort.InferenceSession(a.models + '/FaceDetector.onnx', so, providers=['CPUExecutionProvider'])
    head = ort.InferenceSession(a.models + '/HeadPoseTracker.onnx', so, providers=['CPUExecutionProvider'])
    LM, SC, FR = [], [], []
    pts = None
    for i, img in enumerate(frames(a.video, a.max)):
        if i % a.every: continue
        h, w = img.shape[:2]
        m = None
        if pts is not None: m = points_tf(pts, 256, 256)
        else:
            o = det.run(None, {'input': warp(img, bbox_tf([0, 0, 1, 1], w, h, 300, 'detector'), 300, 300, True)})
            names = [x.name for x in det.get_outputs()]
            d = dict(zip(names, o))
            f = nms(d['output'][0], d['865'][0])
            if f:
                s, x1, y1, x2, y2 = f[0]; y1 -= 0.33 * (y2 - y1)
                m = bbox_tf([x1, y1, x2, y2], w, h, 256, 'sparse')
        lm = np.full((1573, 2), np.nan); sc = 0.0
        if m is not None:
            o = head.run(['landmarks', 'score'], {'input': warp(img, m, 256, 256, False)})
            sc = float(np.ravel(o[1])[0]); l = o[0][0].astype(np.float64)
            px, py = (l[:, 0] + 0.5) * 256, (l[:, 1] + 0.5) * 256
            if sc > 0.5:
                lm = np.stack([m[0] * px + m[1] * py + m[2], m[3] * px + m[4] * py + m[5]], 1); pts = lm
            else: pts = None
        LM.append(lm); SC.append(sc); FR.append(i)
        if i % 100 == 0: print(i, round(sc, 3), flush=True)
    np.savez_compressed(a.out, lm=np.array(LM, np.float32), score=np.array(SC, np.float32), frame=np.array(FR), size=np.array([w, h]))
    print('frames', len(FR), 'tracked', int((np.array(SC) > 0.5).sum()))

if __name__ == '__main__':
    main()

