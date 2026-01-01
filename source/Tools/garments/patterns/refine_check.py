"""The skirt and the dress in numbers, per body type (own_garments.py --npz): drawn skin that comes through the cloth, how far the cloth and its edges are off the skin,
triangles that are folded over in the fitted part. Each line carries what the same check finds in a planted fault. No picture.

  python patterns/refine_check.py <folder> [SwingDress_f_med_nrw ...]      (no names: all)"""
import glob
import os
import sys

import numpy as np
from scipy.spatial import cKDTree

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [HERE, os.path.join(HERE, "..")]
import own_garments as og          # noqa: E402
import refine                      # noqa: E402


def through(V, F, N, drawn, n, value):
    """The points of the drawn skin on the outside of the cloth, 8 mm or more inside its edges, and how far"""
    out = refine.Surface(V, F, N)
    near = np.where((value > 0.1) & (cKDTree(V).query(drawn)[0] < 3.0))[0]
    _, _, at, m = out.on(drawn[near])
    side = np.einsum("ij,ij->i", drawn[near] - at, m)
    aside = np.linalg.norm(drawn[near] - at - side[:, None] * m, axis=1)
    # (not what lies beside an edge: the skin there is meant to be seen)
    _, place = np.unique(np.round(V * 200).astype(np.int64), axis=0, return_inverse=True)
    place = place.ravel()
    e = np.sort(place[np.concatenate([F[:, [0, 1]], F[:, [1, 2]], F[:, [2, 0]]])], 1)
    e, times = np.unique(e[e[:, 0] != e[:, 1]], axis=0, return_counts=True)
    rim = np.isin(place, e[times == 1])
    inner = cKDTree(V[rim]).query(at)[0] > 0.8 if rim.any() else np.ones(len(at), bool)
    hit = (side > 0.0) & (side < 2.5) & (aside < 0.3) & inner & (np.einsum("ij,ij->i", m, n[near]) > 0.2)
    return int(hit.sum()), float(side[hit].max()) if hit.any() else 0.0


def check(path):
    d = np.load(path)
    V, F, N, body, value = d["V"].astype(float), d["F"].astype(np.int64), d["N"].astype(float), d["body"].astype(float), d["skin"]
    head = d["head"].astype(float)
    bt, ht = d["body_tris"].astype(np.int64), d["head_tris"].astype(np.int64)
    n = og.vertex_normals(body, bt)
    drawn = body - n * (0.8 * np.clip((0.9 - value) / 0.8, 0, 1))[:, None]        # (HiddenFaceSettings 0.1, 0.9, 0.8 cm)
    upper = (d["share"][F] < 0.4).all(1)
    count, most = through(V, F[upper], N, drawn, n, value)
    planted, _ = through(V - 1.2 * N, F[upper], N, drawn, n, value)                # (the same with the cloth 1.2 cm further in: must not be 0, or the check sees nothing)
    # the cloth off the whole skin, in the fitted part (the skin on the shoulders beside the neck is the head's mesh)
    skin = refine.Surface(np.concatenate([body, head]), np.concatenate([bt, ht + len(body)]), np.concatenate([n, og.vertex_normals(head, ht)]))
    held = d["share"] < 0.05
    _, _, at, m = skin.on(V[held])
    h = np.einsum("ij,ij->i", V[held] - at, m)
    face = np.cross(V[F[:, 2]] - V[F[:, 0]], V[F[:, 1]] - V[F[:, 0]])
    turned = upper & (np.einsum("ij,ij->i", face, N[F].sum(1)) < 0)
    where = V[F[turned]].mean(1)
    place = " (|x| %.0f..%.0f z %.0f..%.0f)" % (np.abs(where[:, 0]).min(), np.abs(where[:, 0]).max(), where[:, 2].min(), where[:, 2].max()) if turned.any() else ""
    return "%-21s skin through %d (%.2f cm; planted fault %d) | fitted cloth off the skin %.2f %.2f %.2f cm (1, 50, 99 %%), inside it %d | turned %d of %d%s" % (
        os.path.basename(path)[:-4], count, most, planted, *np.percentile(h, (1, 50, 99)), (h < 0).sum(), turned.sum(), upper.sum(), place)

if __name__ == "__main__":
    refine.og = og
    folder, names = sys.argv[1], sys.argv[2:]
    for f in [os.path.join(folder, x + ".npz") for x in names] or sorted(glob.glob(os.path.join(folder, "*.npz"))):
        print(check(f), flush=True)
