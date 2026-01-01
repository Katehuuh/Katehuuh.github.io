"""Depth bench (Tools/webcam/hmr_bench.html) against the ground truth (render_clip.py's bones.txt): per limb, the angle between each
method's direction and the truth's, in the character's component axes (Mirror off: comp = (x, -z, -y) of the camera's x right, y down, z away).
Usage: depth_eval.py <bones.txt> <bench console.log>"""
import sys, json, re, numpy as np
sys.path.insert(0, __import__("os").path.dirname(__import__("os").path.abspath(__file__)))
import mocap_accuracy as M
truth = open(sys.argv[1], encoding="utf-8", errors="replace").read().splitlines()
a = next(i for i, x in enumerate(truth) if "MWH_REC_START" in x); b = next(i for i, x in enumerate(truth) if "MWH_REC_END" in x)
gt, gd = M.parse(truth[a:b], False); gt -= gt[0]; period = gt[-1]
rows = [json.loads(l.split("DEPTH ", 1)[1]) for l in open(sys.argv[2], encoding="utf-8", errors="replace") if "DEPTH {" in l]
rows = [r for r in rows if "w" in r]
T = np.array([r["t"] for r in rows]) / 1000.0; T -= T[0]
# (the character faces the camera: its forward (+Y) is toward the camera, the trackers' z points away)
def comp(v): return np.stack([v[..., 0], -v[..., 2], -v[..., 1]], -1)
MPW = comp(np.array([np.reshape(r["w"], (33, 4))[:, :3] for r in rows]))
VIS = np.array([np.reshape(r["w"], (33, 4))[:, 3] for r in rows])
IMG = np.array([np.reshape(r["i"], (33, 4)) for r in rows])
have_h = all("j3" in r for r in rows)
if have_h: HJ = comp(np.array([np.reshape(r["j3"], (70, 3)) for r in rows]))
# limb -> (from, to) indices: MediaPipe, InstantHMR (MHR70)
MP = {"upperarm_l": (11, 13), "lowerarm_l": (13, 15), "upperarm_r": (12, 14), "lowerarm_r": (14, 16), "thigh_l": (23, 25), "calf_l": (25, 27), "thigh_r": (24, 26), "calf_r": (26, 28)}
HM = {"upperarm_l": (5, 7), "lowerarm_l": (7, 62), "upperarm_r": (6, 8), "lowerarm_r": (8, 41), "thigh_l": (9, 11), "calf_l": (11, 13), "thigh_r": (10, 12), "calf_r": (12, 14)}
def unit(v): return v / np.maximum(np.linalg.norm(v, axis=-1, keepdims=True), 1e-9)
def dirs_from(P, table, trunk):
    d = np.full((len(P), 9, 3), np.nan)
    for k, name in enumerate(M.LIMBS[:8]):
        i, j = table[name]; d[:, k] = unit(P[:, j] - P[:, i])
    d[:, 8] = unit(trunk(P)); return d
mp_trunk = lambda P: (P[:, 11] + P[:, 12]) / 2 - (P[:, 23] + P[:, 24]) / 2
hm_trunk = lambda P: P[:, 69] - (P[:, 9] + P[:, 10]) / 2
methods = {"mp_raw": dirs_from(MPW, MP, mp_trunk)}
if have_h: methods["hmr"] = dirs_from(HJ, HM, hm_trunk)
# cheap depth: each limb's length from the run (a calibration: its 95th percentile), the depth's size from the length its picture leaves,
# the depth's sign from the tracker's own
def bone_len(P, table, sign_from=None):
    d = np.full((len(P), 9, 3), np.nan)
    for k, name in enumerate(M.LIMBS[:8]):
        i, j = table[name]; v = P[:, j] - P[:, i]
        L = np.nanpercentile(np.linalg.norm(v, axis=-1), 95)
        xy = np.linalg.norm(v[:, [0, 2]], axis=-1)
        dz = np.sqrt(np.maximum(L * L - xy * xy, 0.0)) * np.sign(v[:, 1] + 1e-9)
        d[:, k] = unit(np.stack([v[:, 0], np.where(xy < L, dz, v[:, 1]), v[:, 2]], -1))
    d[:, 8] = unit(mp_trunk(P)); return d
methods["mp_len"] = bone_len(MPW, MP)
def truth_at(t):
    k = np.searchsorted(gt, np.mod(t, period)); return gd[np.clip(k, 0, len(gt) - 1)]
ref = methods["mp_raw"]
off = min((np.nanmean(M.angles(ref[:, :8], truth_at(T + o)[:, :8])), o) for o in np.arange(0, period, 1 / 60))[1]
G = truth_at(T + off)[:, :9]
fwd = (G[:, 0, 1] < -0.4) | (G[:, 2, 1] < -0.4)   # an upper arm toward the camera
print("frames", len(rows), "offset", round(off, 2), "toward-camera frames", int(fwd.sum()))
mp_ms = np.array([r["mpMs"] for r in rows]); print("mediapipe ms median %.1f p95 %.1f" % (np.median(mp_ms), np.percentile(mp_ms, 95)))
if have_h:
    nm = np.array([r["netMs"] for r in rows]); bm = np.array([r["bodyMs"] for r in rows])
    print("hmr net ms median %.1f p95 %.1f; mhr-body ms median %.1f p95 %.1f" % (np.median(nm), np.percentile(nm, 95), np.median(bm), np.percentile(bm, 95)))
names = M.LIMBS[:9]
for mname, D in methods.items():
    e = M.angles(D, G)
    jit = np.degrees(np.arccos(np.clip(np.sum(D[1:] * D[:-1], -1), -1, 1)))
    print("%-7s all %5.1f | arms %5.1f legs %5.1f trunk %5.1f | toward-camera arms %5.1f trunk %5.1f | step median %.2f deg" % (mname, np.nanmean(e[:, :8]),
        np.nanmean(e[:, :4]), np.nanmean(e[:, 4:8]), np.nanmean(e[:, 8]), np.nanmean(e[fwd][:, :4]), np.nanmean(e[fwd][:, 8]), np.nanmedian(jit[:, :8])))
    print("        " + " ".join("%s=%.1f" % (n.replace("upperarm", "ua").replace("lowerarm", "fa"), np.nanmean(e[:, i])) for i, n in enumerate(names)))
np.savez(sys.argv[2] + ".npz", T=T, G=G, MPW=MPW, VIS=VIS, IMG=IMG, off=off, **({"HJ": HJ} if have_h else {}))
