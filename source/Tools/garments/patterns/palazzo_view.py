"""Pictures of what palazzo.py made (--npz), without the engine: the trousers on a grey dummy that wears a plain top, from the front, a quarter, the side and the back.
The dummy's own skin is drawn only where the clothes leave it (head, forearms, feet); what comes through the cloth is counted (palazzo_check.py), not looked at.

  python palazzo_view.py <folder> <out.jpg> <type> [<type> ...] [--close (the hips and the crotch, larger)] [--sheet]"""
import argparse
import os
import sys

import numpy as np
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))
import own_garments_view as ov  # noqa: E402


def tube(rings):
    """Rings of points (rows from the top down) as triangles, closed on top"""
    rows, n = rings.shape[:2]
    i = np.arange(rows * n).reshape(rows, n)
    a, b, c, d = i[:-1], np.roll(i, -1, 1)[:-1], np.roll(i, -1, 1)[1:], i[1:]
    t = np.concatenate([np.stack([a, b, c], -1).reshape(-1, 3), np.stack([a, c, d], -1).reshape(-1, 3)])
    lid = len(t) and np.stack([np.full(n, rows * n), np.roll(i[0], -1), i[0]], -1)
    return np.concatenate([rings.reshape(-1, 3), rings[0].mean(0)[None]]), np.concatenate([t, lid])


def parts_of(d):
    body, tris = d["body"].astype(np.float64), d["body_tris"]
    bare, sleeve = d["bare"], d["sleeve"]
    n = ov.normals(body, tris)
    out = [(body, tris[bare[tris].all(1)], (150, 150, 155)), (d["head"].astype(np.float64), d["head_tris"], (150, 150, 155))]
    # (the top: the trunk's hull a finger wider, and sleeves; which way the body's normals go does not matter to the shade)
    out.append((*tube(d["top_rings"].astype(np.float64)), (196, 192, 184)))
    away = np.where((np.einsum("ij,ij->i", n, body - body.mean(0)) > 0).mean() > 0.5, 1.0, -1.0)
    out.append((body + away * n * 0.9, tris[sleeve[tris].all(1)], (196, 192, 184)))
    out.append((d["V"].astype(np.float64), d["F"], (74, 96, 140)))
    return out


def main():
    p = argparse.ArgumentParser()
    p.add_argument("folder")
    p.add_argument("out")
    p.add_argument("types", nargs="+")
    p.add_argument("--close", action="store_true")
    p.add_argument("--sheet", action="store_true", help="one quarter view a type, six beside each other")
    a = p.parse_args()
    rows = []
    if a.sheet:
        one = [ov.view(parts_of(np.load("%s/PalazzoTrousers_%s.npz" % (a.folder, kind))), (0.6, np.pi - 0.6)[k % 12 >= 6], (195, 385), 2.05, 90.0) for k, kind in enumerate(a.types)]
        rows = [np.concatenate(one[k:k + 6], 1) for k in range(0, len(one), 6)]
    for kind in [] if a.sheet else a.types:
        d = np.load("%s/PalazzoTrousers_%s.npz" % (a.folder, kind))
        parts = parts_of(d)
        if a.close:
            z = float(d["z"][20])
            rows.append(np.concatenate([ov.view(parts, t, (390, 560), 9.5, z) for t in (0.0, np.pi / 2, np.pi)], 1))
        else:
            rows.append(np.concatenate([ov.view(parts, t, (290, 780), 4.25, 88.0) for t in (0.0, 0.7, np.pi / 2, np.pi)], 1))
    Image.fromarray(np.concatenate(rows, 0).clip(0, 255).astype(np.uint8)).save(a.out, quality=90)


if __name__ == "__main__":
    main()
