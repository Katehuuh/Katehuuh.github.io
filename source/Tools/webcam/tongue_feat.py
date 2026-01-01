"""The tongue check offline, the module's numbers exactly (Web/mwh-webcam.mjs: mouthMap, mouthStats, Tongue): per frame the lip-coloured
area inside the outer lip line against the neutral frames', and the dark and pale shares. Landmarks from face_offline.py.
  python -I Tools/webcam/tongue_feat.py <video> <landmarks.npz> <out.csv> [--calib FIRST COUNT]   (Docs/CYCLE4.md, Face details)"""
import sys, subprocess, argparse, csv, math
import numpy as np
MOUTH, BINS, LIPS, N_L = 48, 32, 838, 56
def warp_crop(img, m):
    h, w = img.shape[:2]
    c, r = np.meshgrid(np.arange(MOUTH, dtype=np.float64), np.arange(MOUTH, dtype=np.float64))
    X = m[0] * c + m[2]; Y = m[4] * r + m[5]
    x1, x2, y1, y2 = np.floor(X), np.ceil(X), np.floor(Y), np.ceil(Y)
    ok = (x1 >= 0) & (x2 < w) & (y1 >= 0) & (y2 < h)
    xi1, xi2 = np.clip(x1, 0, w - 1).astype(int), np.clip(x2, 0, w - 1).astype(int)
    yi1, yi2 = np.clip(y1, 0, h - 1).astype(int), np.clip(y2, 0, h - 1).astype(int)
    wx1 = (x2 - X)[..., None]; wx2 = 1 - wx1; wy1 = (y2 - Y)[..., None]; wy2 = 1 - wy1
    f = img.astype(np.float64)
    s = np.floor(wx1 * wy1 * f[yi1, xi1] + wx2 * wy1 * f[yi1, xi2] + wx1 * wy2 * f[yi2, xi1] + wx2 * wy2 * f[yi2, xi2]) / 255
    s[~ok] = 0
    return s
def stats(img, lm):
    o = lm[LIPS:LIPS + N_L]
    c = o.mean(0); side = 2 * np.hypot(*(o[0] - o[28]))
    m = [side / MOUTH, 0, c[0] - side / 2, 0, side / MOUTH, c[1] - side / 2]
    crop = warp_crop(img, m)
    px = (o[:, 0] - m[2]) / m[0]; py = (o[:, 1] - m[5]) / m[4]
    x, y = o[:, 0], o[:, 1]
    area = abs(np.dot(x, np.roll(y, -1)) - np.dot(np.roll(x, -1), y)) / 2
    eye = np.hypot(*(lm[838 + 56] - lm[838 + 86]))
    hist = np.zeros(BINS); pale = np.zeros(BINS)
    for r in range(MOUTH):
        xs = []
        for k in range(N_L):
            j = (k + 1) % N_L
            if (py[k] > r) != (py[j] > r): xs.append(px[k] + (r - py[k]) * (px[j] - px[k]) / (py[j] - py[k]))
        xs.sort()
        for s0 in range(0, len(xs) - 1, 2):
            for cc in range(max(0, math.ceil(xs[s0])), min(MOUTH - 1, math.floor(xs[s0 + 1])) + 1):
                R, G, B = crop[r, cc]
                b = max(0, min(BINS - 1, int((0.299 * R + 0.587 * G + 0.114 * B) * BINS)))
                hist[b] += 1
                if max(R, G, B) - min(R, G, B) < 0.25 * max(R, G, B): pale[b] += 1
    return area / eye ** 2, hist, pale, eye
def mass(st, ylip):
    a, hist, pale, _ = st
    yc = (np.arange(BINS) + 0.5) / BINS
    off = hist[yc < 0.5 * ylip].sum() + pale[yc > 1.1 * ylip].sum()
    tot = hist.sum()
    return a * (1 - off / tot) if tot else 0, hist[yc < 0.5 * ylip].sum() / max(tot, 1), pale[yc > 1.1 * ylip].sum() / max(tot, 1)
def main():
    ap = argparse.ArgumentParser(); ap.add_argument('video'); ap.add_argument('npz'); ap.add_argument('out'); ap.add_argument('--calib', type=int, nargs=2, default=[0, 30])
    a = ap.parse_args()
    d = np.load(a.npz); LM = d['lm']; w, h = [int(x) for x in d['size']]; FR = list(d['frame'])
    p = subprocess.Popen(['ffmpeg', '-v', 'error', '-i', a.video, '-f', 'rawvideo', '-pix_fmt', 'rgb24', '-'], stdout=subprocess.PIPE)
    S = {}; i = 0; want = {f: k for k, f in enumerate(FR)}
    while i <= FR[-1]:
        b = p.stdout.read(w * h * 3)
        if len(b) < w * h * 3: break
        k = want.get(i)
        if k is not None and not np.isnan(LM[k, 0, 0]): S[i] = stats(np.frombuffer(b, np.uint8).reshape(h, w, 3), LM[k].astype(np.float64))
        i += 1
    p.kill()
    cal = [S[f] for f in FR if a.calib[0] <= f < a.calib[0] + a.calib[1] and f in S]
    H = sum(s[1] for s in cal); cum = np.cumsum(H); b = int(np.searchsorted(cum, H.sum() / 2, side='right')); ylip = (b + 0.5) / BINS
    m0 = float(np.median([mass(s, ylip)[0] for s in cal]))
    with open(a.out, 'w', newline='') as fh:
        wr = csv.writer(fh); wr.writerow(['frame', 'eye', 'area', 'rel', 'dark', 'pale'])
        for f in FR:
            if f not in S: wr.writerow([f, '', '', '', '', '']); continue
            mm, dk, pl = mass(S[f], ylip)
            wr.writerow([f, f'{S[f][3]:.1f}', f'{S[f][0]:.4f}', f'{mm / m0:.3f}', f'{dk:.3f}', f'{pl:.3f}'])
    print('ylip', round(ylip, 3), 'mass0', round(m0, 4), 'frames', len(S))
main()

