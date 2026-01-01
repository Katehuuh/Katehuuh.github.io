"""shirt_fold.py <folder with T_f_top_shirt_N.png and T_f_top_shirt_AO.png> <out folder>: the women's Shirt has the crease of a shirt that was tucked in baked into its normal map and its occlusion map, a dark line right across the
belly and the back, also where the cloth is smooth (its geometry is made round by mwh.Outfit.EaseUv). Along that line (found per texture row: the ridge of the slope, a cheapest path) both maps are drawn anew from what lies beside it."""
import sys
import numpy as np
from PIL import Image
Image.MAX_IMAGE_PIXELS = None
SRC, OUT = sys.argv[1], sys.argv[2]
# (u from, u to: where the line is looked for; v from, v to; over how much of v the cloth beside it is evened: folds that run into the line slantwise would go on across it as stripes)
LINES = ((0.795, 0.856, 0.000, 0.452, 0.003), (0.739, 0.768, 0.492, 0.732, 0.016))
W1, W2, SIDE = 0.0095, 0.0165, 0.004          # full within W1 of the line, none past W2, the cloth beside it is read over SIDE from there

def path(R, u0, u1, v0, v1, step=8):
    """the line's u per row of the map, from the strongest slope along u (R: 0..1), by a cheapest path over a smaller copy"""
    H, W = R.shape; rows = np.arange(int(v0 * H), int(v1 * H)); a, b = int(u0 * W), int(u1 * W); r = rows[::step]; S = R[r][:, a:b].astype(float); n = S.shape[1] // step; S = S[:, :n * step].reshape(len(r), n, step).mean(2)
    k = np.ones(3) / 3; S = np.apply_along_axis(lambda x: np.convolve(np.pad(x, 1, 'edge'), k, 'valid'), 1, S); S = np.apply_along_axis(lambda x: np.convolve(np.pad(x, 4, 'edge'), np.ones(9) / 9, 'valid'), 0, S); C = -(S - S.mean(1, keepdims=True)) * 10
    D = C.copy(); back = np.zeros(D.shape, int)
    for i in range(1, len(D)):
        P = np.pad(D[i - 1], 2, constant_values=1e9); c = np.stack([P[j:j + n] + .25 * abs(j - 2) for j in range(5)]); back[i] = c.argmin(0) - 2; D[i] += c.min(0)
    at = np.zeros(len(D), int); at[-1] = D[-1].argmin()
    for i in range(len(D) - 1, 0, -1): at[i - 1] = np.clip(at[i] + back[i, at[i]], 0, n - 1)
    u = a + (at + .5) * step; u = np.convolve(np.pad(u, 6, 'edge'), np.ones(13) / 13, 'valid'); return rows, np.interp(rows, r, u)

def bridge(M, rows, u, chans, even):
    """each row between the two sides of the line: straight from one to the other, softly joined"""
    H, W, _ = M.shape; w1, w2, sd = int(W1 * W), int(W2 * W), max(int(SIDE * W), 2); x = np.arange(-w2 - sd, w2 + sd + 1); t = np.clip((x + w2) / (2. * w2), 0, 1); m = np.clip((w2 - abs(x)) / float(w2 - w1), 0, 1); m = m * m * (3 - 2 * m)
    # (it comes in and goes out over a hundredth of the map, not at one row; at the map's own edge it is whole)
    v = rows / float(H); e = np.clip(np.minimum(np.where(v[0] > .01, (v - v[0]) / .01, 1.), (v[-1] - v) / .01), 0, 1); m = m[None] * (e * e * (3 - 2 * e))[:, None]
    left, right = [], []; cols = np.rint(u).astype(int)[:, None] + x[None]; ok = (cols >= 0) & (cols < W); cols = np.clip(cols, 0, W - 1)
    for c in chans:
        S = M[rows[:, None], cols, c].astype(np.float32); L, Rr = S[:, :sd].mean(1), S[:, -sd:].mean(1); k = int(.5 * even * H) * 2 + 1; g = np.ones(k) / k
        L, Rr = (np.convolve(np.pad(q, k // 2, 'edge'), g, 'valid') for q in (L, Rr)); B = L[:, None] * (1 - t) + Rr[:, None] * t; N = S * (1 - m) + B * m; M[rows[:, None], cols, c] = np.where(ok, N, S)

nim = Image.open(SRC + '/T_f_top_shirt_N.png'); N = np.asarray(nim).astype(np.float32).copy(); aim = Image.open(SRC + '/T_f_top_shirt_AO.png'); A = np.asarray(aim).astype(np.float32).copy(); found = []
for u0, u1, v0, v1, even in LINES:
    rows, u = path(N[..., 0] / 255., u0, u1, v0, v1); found.append((rows, u)); print('line', (u0, u1, v0, v1), 'u %.3f..%.3f' % (u.min() / N.shape[1], u.max() / N.shape[1])); bridge(N, rows, u, (0, 1), even)
    f = A.shape[0] / N.shape[0]; ra = np.arange(int(v0 * A.shape[0]), int(v1 * A.shape[0])); bridge(A, ra, np.interp(ra, rows * f, u * f), (0,), even)
s = N[..., :2] / 127.5 - 1; N[..., 2] = (np.sqrt(np.clip(1 - (s ** 2).sum(2), 0, 1)) + 1) * 127.5
Image.fromarray(np.clip(np.rint(N), 0, 255).astype(np.uint8), nim.mode).save(OUT + '/T_f_top_shirt_N.png', compress_level=3); Image.fromarray(np.clip(np.rint(A), 0, 255).astype(np.uint8), aim.mode).save(OUT + '/T_f_top_shirt_AO.png', compress_level=3)
np.save(OUT + '/lines.npy', np.concatenate([np.stack([r / N.shape[0], u / N.shape[1]], 1) for r, u in found])); print('written')