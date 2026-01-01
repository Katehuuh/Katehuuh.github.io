"""Numbers of what palazzo.py made (--npz), no picture: skin that stands out of the cloth, a leg's cloth on the other leg's side, folds turned over, how the waistband
lies, where the hem is over the foot.

  python palazzo_check.py <folder> [<type> ...]"""
import glob
import os
import sys

import numpy as np
from scipy.spatial import cKDTree

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))
import own_garments as og  # noqa: E402


def main():
    folder = sys.argv[1]
    types = sys.argv[2:] or [os.path.basename(f)[len("PalazzoTrousers_"):-4] for f in sorted(glob.glob(folder + "/PalazzoTrousers_*.npz"))]
    print("%-10s %28s %18s %16s %22s %14s %12s" % ("type", "skin out: drawn (cm) culled", "legs apart (cm)", "folds > 100 deg", "band off skin 5/50/95 %", "hem over sole", "winding"))
    for kind in types:
        d = np.load("%s/PalazzoTrousers_%s.npz" % (folder, kind))
        V, N, F, P, body = d["V"], d["N"], d["F"], d["P"], d["body"]
        outer = int(d["outer"])
        face = F[(F < outer).all(1)]
        # (the skin under the cloth, against the cloth's triangles nearest to it: how far it is on their outer side)
        z0, z1 = P[:, -1, :, 2].max() + 1.0, P[:, 0, :, 2].min() - 1.0
        near_body = (body[:, 2] > z0) & (body[:, 2] < z1) & (np.abs(body[:, 0]) < 45) & ~d["sleeve"] & (d["skin"] < 1.01)
        arms = d["arm"] if "arm" in d else np.zeros(len(body))
        near_body &= arms < 0.3
        centre = V[face].mean(1)
        dist, i = cKDTree(centre).query(body[near_body])
        n = N[face[i]].mean(1)
        n /= np.linalg.norm(n, axis=1, keepdims=True)
        out = np.einsum("ij,ij->i", body[near_body] - centre[i], n)
        out = np.where(dist < 6.0, out, -1.0)
        drawn = d["skin"][near_body] > 0.05
        # (the winding against the normals: the same sign as own_garments' garments)
        w = np.cross(V[face[:, 1]] - V[face[:, 0]], V[face[:, 2]] - V[face[:, 0]])
        sign = np.einsum("ij,ij->i", w, N[face].mean(1))
        # (neighbouring triangles' angle)
        unit = w / np.maximum(np.linalg.norm(w, axis=1, keepdims=True), 1e-9)
        edges = {}
        turned = 0
        for t, (a, b, e) in enumerate(face):
            for x, y in ((a, b), (b, e), (e, a)):
                k = (min(x, y), max(x, y))
                if k in edges:
                    turned += float(unit[edges[k]] @ unit[t]) < -0.17
                else:
                    edges[k] = t
        band = cKDTree(body).query(P[:, 0].reshape(-1, 3))[0]
        apart = P[0, 21:, :, 0].min() - P[1, 21:, :, 0].max()
        print("%-10s %8d %5.2f %8d %5.2f %14.2f %16d %12.2f %4.2f %4.2f %14.1f %8.3f %d" % (
            kind, (out[drawn] > 0.02).sum(), max(out[drawn].max(), 0), (out[~drawn] > 0.02).sum(), max(out[~drawn].max(), 0), apart, turned, *np.percentile(band, (5, 50, 95)),
            P[:, -1, :, 2].min() - body[:, 2].min(), (sign > 0).mean(), len(V)))


if __name__ == "__main__":
    main()
