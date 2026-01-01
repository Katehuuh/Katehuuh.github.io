"""The webcam module's face finding and mouth picture offline, per frame of a video (Docs/CYCLE6.md, Webcam tongue and lips): Epic's
detector and head network as face_offline.py runs them (CPU onnxruntime), then the tongue check's 48 x 48 mouth picture exactly as the
module cuts it (Web/mwh-webcam.mjs mouthMap and WARP_WGSL: the outer lip line's centre, twice the mouth's width, bilinear, floored).
Writes <out>.npz: lm (frames x 1573 x 2, picture pixels, nan when lost), score, eye (the eyes' outer corners apart, px), crop (frames x 48 x
48 x 3, uint8; zeros when lost), big (frames x 96 x 96 x 3: the same square at twice the size, for the eye), frame, size.
  python -I Tools/webcam/mouth_data.py <Content/MwhWebcam> <video> <out.npz> [--max N] [--every K] [--fps F] [--scale WxH]
--fps / --scale resample the video first (ffmpeg), as a webcam would deliver it (e.g. 15 fps: the head network's rate)."""
import argparse, json, math, subprocess, sys
from pathlib import Path
import numpy as np
import onnxruntime as ort

sys.path.insert(0, str(Path(__file__).resolve().parent))
from face_offline import bbox_tf, points_tf, warp, nms   # (the module's steps; face_offline only runs main() as a script)

MOUTH, LIPS, N_L, EYE_A, EYE_B = 48, 838, 56, 838 + 56, 838 + 86

def mouth_map(lm, size=MOUTH):
    o = lm[LIPS:LIPS + N_L]
    c = o.mean(0); side = 2 * np.hypot(*(o[0] - o[28]))
    return [side / size, 0, c[0] - side / 2, 0, side / size, c[1] - side / 2]

def crop(img, m, size):
    h, w = img.shape[:2]
    c, r = np.meshgrid(np.arange(size, dtype=np.float64), np.arange(size, dtype=np.float64))
    X = m[0] * c + m[2]; Y = m[4] * r + m[5]
    x1, x2, y1, y2 = np.floor(X), np.ceil(X), np.floor(Y), np.ceil(Y)
    ok = (x1 >= 0) & (x2 < w) & (y1 >= 0) & (y2 < h)
    xi1, xi2 = np.clip(x1, 0, w - 1).astype(int), np.clip(x2, 0, w - 1).astype(int)
    yi1, yi2 = np.clip(y1, 0, h - 1).astype(int), np.clip(y2, 0, h - 1).astype(int)
    wx1 = (x2 - X)[..., None]; wx2 = 1 - wx1; wy1 = (y2 - Y)[..., None]; wy2 = 1 - wy1
    f = img.astype(np.float64)
    s = np.floor(wx1 * wy1 * f[yi1, xi1] + wx2 * wy1 * f[yi1, xi2] + wx1 * wy2 * f[yi2, xi1] + wx2 * wy2 * f[yi2, xi2])
    s[~ok] = 0
    return s.astype(np.uint8)

def frames(path, maxn, fps, scale):
    vf = []
    if fps: vf.append(f'fps={fps}')
    if scale:
        W, H = scale.split('x')
        vf.append(f'scale={W}:{H}:force_original_aspect_ratio=decrease:flags=area,pad={W}:{H}:(ow-iw)/2:(oh-ih)/2:color=gray')
    if scale: w, h = [int(v) for v in scale.split('x')]
    else:
        p = subprocess.run(['ffprobe', '-v', 'error', '-select_streams', 'v:0', '-show_entries', 'stream=width,height', '-of', 'json', path], capture_output=True, text=True)
        s = json.loads(p.stdout)['streams'][0]; w, h = s['width'], s['height']
    cmd = ['ffmpeg', '-v', 'error', '-i', path] + (['-vf', ','.join(vf)] if vf else []) + ['-f', 'rawvideo', '-pix_fmt', 'rgb24', '-']
    proc = subprocess.Popen(cmd, stdout=subprocess.PIPE)
    n = 0
    while maxn <= 0 or n < maxn:
        b = proc.stdout.read(w * h * 3)
        if len(b) < w * h * 3: break
        yield np.frombuffer(b, np.uint8).reshape(h, w, 3); n += 1
    proc.kill()

def main():
    ap = argparse.ArgumentParser(); ap.add_argument('models'); ap.add_argument('video'); ap.add_argument('out')
    ap.add_argument('--max', type=int, default=0); ap.add_argument('--every', type=int, default=1)
    ap.add_argument('--fps', type=float, default=0); ap.add_argument('--scale', default='')
    ap.add_argument('--threads', type=int, default=4)
    a = ap.parse_args()
    so = ort.SessionOptions(); so.log_severity_level = 3; so.intra_op_num_threads = a.threads
    det = ort.InferenceSession(a.models + '/FaceDetector.onnx', so, providers=['CPUExecutionProvider'])
    head = ort.InferenceSession(a.models + '/HeadPoseTracker.onnx', so, providers=['CPUExecutionProvider'])
    LM, SC, FR, EY, CR, BG = [], [], [], [], [], []
    pts = None; w = h = 0
    for i, img in enumerate(frames(a.video, a.max, a.fps, a.scale)):
        if i % a.every: continue
        h, w = img.shape[:2]
        m = None
        if pts is not None: m = points_tf(pts, 256, 256)
        else:
            o = det.run(None, {'input': warp(img, bbox_tf([0, 0, 1, 1], w, h, 300, 'detector'), 300, 300, True)})
            d = dict(zip([x.name for x in det.get_outputs()], o))
            f = nms(d['output'][0], d['865'][0])
            if f:
                f = max(f, key=lambda t: (t[3] - t[1]) * (t[4] - t[2]))
                s, x1, y1, x2, y2 = f; y1 -= 0.33 * (y2 - y1)
                m = bbox_tf([x1, y1, x2, y2], w, h, 256, 'sparse')
        lm = np.full((1573, 2), np.nan); sc = 0.0
        if m is not None:
            o = head.run(['landmarks', 'score'], {'input': warp(img, m, 256, 256, False)})
            sc = float(np.ravel(o[1])[0]); l = o[0][0].astype(np.float64)
            px, py = (l[:, 0] + 0.5) * 256, (l[:, 1] + 0.5) * 256
            if sc > 0.5:
                lm = np.stack([m[0] * px + m[1] * py + m[2], m[3] * px + m[4] * py + m[5]], 1); pts = lm
            else: pts = None
        if np.isnan(lm[0, 0]):
            CR.append(np.zeros((MOUTH, MOUTH, 3), np.uint8)); BG.append(np.zeros((96, 96, 3), np.uint8)); EY.append(0.0)
        else:
            CR.append(crop(img, mouth_map(lm), MOUTH)); BG.append(crop(img, mouth_map(lm, 96), 96))
            EY.append(float(np.hypot(*(lm[EYE_A] - lm[EYE_B]))))
        LM.append(lm.astype(np.float32)); SC.append(sc); FR.append(i)
    np.savez_compressed(a.out, lm=np.array(LM, np.float32), score=np.array(SC, np.float32), frame=np.array(FR), size=np.array([w, h]),
                        eye=np.array(EY, np.float32), crop=np.array(CR), big=np.array(BG))
    ey = np.array(EY); tr = ey > 0
    print(Path(a.video).name, 'frames', len(FR), 'tracked', int(tr.sum()), 'eye median', round(float(np.median(ey[tr])), 1) if tr.any() else 0)

if __name__ == '__main__':
    main()
