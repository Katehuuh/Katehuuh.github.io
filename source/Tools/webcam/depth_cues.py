r"""Cheap depth cues for the arms, tried offline on the depth bench' MediaPipe points against the recorded clip (Docs/CYCLE4.md, Tracking):
the bone's length (percentiles), the picture's points for the direction across it, the depth's sign kept over time, hidden points inside the
trunk, the hand's size against the shoulders. Usage: depth_cues.py <bench console.log>.npz (written by depth_eval.py)"""
import sys, numpy as np
sys.path.insert(0, __import__("os").path.dirname(__import__("os").path.abspath(__file__)))
import mocap_accuracy as M
Z = np.load(sys.argv[1]); G, P, IMG, VIS = Z["G"], Z["MPW"], Z["IMG"], Z["VIS"]
def unit(v): return v / np.maximum(np.linalg.norm(v, axis=-1, keepdims=True), 1e-9)
ARMS = [(11, 13), (13, 15), (12, 14), (14, 16)]
g = G[:, :4]; toward, away = g[..., 1] > 0.4, g[..., 1] < -0.4
def report(name, D):
    e = M.angles(D, g); print("%-28s all %5.1f toward %5.1f away %5.1f other %5.1f" % (name, e.mean(), e[toward].mean(), e[away].mean(), e[~toward & ~away].mean()))
raw = np.stack([P[:, j] - P[:, i] for i, j in ARMS], 1)
report("raw", unit(raw))
def with_len(V, L, sign):
    xy = np.linalg.norm(V[..., [0, 2]], axis=-1); dz = np.sqrt(np.maximum(L ** 2 - xy ** 2, 0)) * sign
    return unit(np.stack([V[..., 0], np.where(xy < L, dz, V[..., 1] * 0), V[..., 2]], -1))
n3 = np.linalg.norm(raw, axis=-1)
for p in (50, 75, 90):
    L = np.percentile(n3, p, axis=0); report("len p%d, sign mp" % p, with_len(raw, L, np.sign(raw[..., 1])))
# lengths from the body's proportions: upper arm and forearm against the shoulders' width (calibration at the start: the first 2 s)
sh = np.linalg.norm(P[:, 11] - P[:, 12], axis=-1)
L0 = np.median(n3[:24], axis=0); report("len first 2 s (A pose)", with_len(raw, L0, np.sign(raw[..., 1])))
# 2D from the picture (weak perspective: metres per picture unit from the trunk), depth by length
asp = 16 / 9
def img_vec(i, j): v = IMG[:, j, :2] - IMG[:, i, :2]; return np.stack([v[:, 0] * asp, -v[:, 1]], -1)
trunk_img = np.linalg.norm(img_vec(23, 11) + img_vec(24, 12), axis=-1) / 2
trunk_w = (np.linalg.norm(P[:, 11] - P[:, 23], axis=-1) + np.linalg.norm(P[:, 12] - P[:, 24], axis=-1)) / 2
k = np.median(trunk_w) / np.maximum(trunk_img, 1e-6)
img_xy = np.stack([img_vec(i, j) * k[:, None] for i, j in ARMS], 1)
V2 = np.stack([img_xy[..., 0], raw[..., 1], img_xy[..., 1]], -1)
report("image xy, mp depth", unit(V2))
report("image xy, len p75", with_len(V2, np.percentile(n3, 75, axis=0), np.sign(raw[..., 1])))
# temporal sign: the sign may change only where the limb lies near the picture's plane (its picture as long as most of it)
def cont(V, L, thr=0.75, conf=0.45):
    xy = np.linalg.norm(V[..., [0, 2]], axis=-1); out = np.sign(V[..., 1]).copy()
    for t in range(1, len(V)):
        for k2 in range(V.shape[1]):
            near = xy[t, k2] > thr * L[k2]; strong = abs(V[t, k2, 1]) > conf * L[k2]
            out[t, k2] = np.sign(V[t, k2, 1]) if (near or strong) else out[t - 1, k2]
    return out
L75 = np.percentile(n3, 75, axis=0)
report("len p75, sign continuity", with_len(raw, L75, cont(raw, L75)))
# visibility: an elbow or wrist the tracker calls hidden, inside the trunk's box in the picture: behind the body
vis = np.stack([VIS[:, j] for i, j in ARMS], 1)
x0 = np.minimum(IMG[:, 11, 0], IMG[:, 12, 0]); x1 = np.maximum(IMG[:, 11, 0], IMG[:, 12, 0]); y0 = np.minimum(IMG[:, 11, 1], IMG[:, 12, 1]); y1 = np.maximum(IMG[:, 23, 1], IMG[:, 24, 1])
inside = np.stack([(IMG[:, j, 0] > x0) & (IMG[:, j, 0] < x1) & (IMG[:, j, 1] > y0) & (IMG[:, j, 1] < y1) for i, j in ARMS], 1)
sgn = np.where((vis < 0.5) & inside, -1.0, np.sign(raw[..., 1]))
report("len p75, hidden in trunk = back", with_len(raw, L75, sgn))
print("hidden-in-trunk frames", int(((vis < 0.5) & inside).sum()), "of which truly away", int(((vis < 0.5) & inside & away).sum()))
print("visibility: toward %.2f away %.2f other %.2f" % (vis[toward].mean(), vis[away].mean(), vis[~toward & ~away].mean()))
# hand size against the shoulders (both in the picture): a hand nearer the camera looks bigger
hs = [np.linalg.norm(img_vec(15, 19), axis=-1), np.linalg.norm(img_vec(16, 20), axis=-1)]
shw = np.linalg.norm(img_vec(11, 12), axis=-1)
for side, (k2, w) in enumerate(((1, 15), (3, 16))):
    r = hs[side] / shw; r0 = np.median(r[:24]); gz = G[:, k2, 1]
    c = np.corrcoef(r / r0, gz)[0, 1]; print("hand size ratio vs truth forearm depth: corr %.2f; away mean %.2f toward mean %.2f" % (c, (r / r0)[gz < -0.4].mean(), (r / r0)[gz > 0.4].mean()))
