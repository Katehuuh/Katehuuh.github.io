"""Pictures of what cape.py made (--npz), without the engine: the cape on the grey dummy, always dressed under it (the swing dress of own_garments.py).

  python patterns/cape_view.py <folder of the cape> <folder of the dress> <out.jpg> f_med_nrw[,f_med_ovw ...] [--turns 0,0.7,1.57,3.14 or turn/up: 0.7/0.4] [--zoom neck]"""
import argparse
import os
import sys

import numpy as np
from PIL import Image
from scipy.spatial import cKDTree

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))
import own_garments_view as ov  # noqa: E402

DUMMY, DRESS = (150, 150, 155), (196, 186, 170)
COLOURS = {"front": (70, 104, 124), "back": (70, 104, 124), "hood": (70, 104, 124), "lining": (176, 132, 84), "horn": (120, 78, 44), "tab": (110, 72, 44), "cord": (96, 64, 40)}


def tucked(p, V, N, tris):
    """The dress under the cape: what stands out through it is taken in to just under it (the game tucks and lifts layers too)"""
    centre = V[tris].mean(1)
    n = np.cross(V[tris[:, 2]] - V[tris[:, 0]], V[tris[:, 1]] - V[tris[:, 0]])
    n /= np.maximum(np.linalg.norm(n, axis=1, keepdims=True), 1e-9)
    n *= np.where(np.einsum("ij,ij->i", n, N[tris].mean(1)) < 0, -1.0, 1.0)[:, None]
    out = p.copy()
    tree = cKDTree(centre)
    for _ in range(2):
        d, i = tree.query(out)
        h = np.einsum("ij,ij->i", out - centre[i], n[i])
        move = np.where((h > -0.6) & (d < 9.0), -0.6 - h, 0.0)
        out += np.clip(move, -8, 0)[:, None] * n[i]
    return out


def parts_of(cape, dress, kind):
    d = np.load(os.path.join(cape, "HoodedCape_%s.npz" % kind))
    u = np.load(os.path.join(dress, "SwingDress_%s.npz" % kind))
    f = lambda x: x.astype(np.float64)
    V, F, piece, names = f(d["V"]), d["F"], d["part"], [str(n) for n in d["part_names"]]
    of = piece[F[:, 0]]
    body = F[(F < int(d["outer"])).all(1) & (of < 2)]
    out = [(f(d["body"]), d["body_tris"], DUMMY), (f(d["head"]), d["head_tris"], DUMMY), (tucked(f(u["V"]), V, f(d["N"]), body), u["F"], DRESS)]
    for k, name in enumerate(names):
        if (of == k).any():
            out.append((V, F[of == k], COLOURS[name]))
    return out, d


def tipped(p, turn, up, middle):
    """Turned and seen from up radians over the horizon"""
    c, s, cu, su = np.cos(turn), np.sin(turn), np.cos(up), np.sin(up)
    x, y, z = p[:, 0] * c - p[:, 1] * s, p[:, 0] * s + p[:, 1] * c, p[:, 2] - middle
    return np.stack([x, y * cu + z * su, z * cu - y * su + middle], 1)


def main():
    p = argparse.ArgumentParser()
    p.add_argument("cape")
    p.add_argument("dress")
    p.add_argument("out")
    p.add_argument("types")
    p.add_argument("--turns", default="0,0.7,1.5708,3.1416")
    p.add_argument("--zoom", default="")
    a = p.parse_args()
    rows = []
    for kind in a.types.split(","):
        parts, d = parts_of(a.cape, a.dress, kind)
        top = float(np.nanmax(d["P"][..., 2]))
        size, scale, middle = ((560, 560), 13.0, top - 8.0) if a.zoom == "neck" else ((560, 420), 34.0, top - 6.0) if a.zoom == "toggle" else ((620, 780), 6.4, top - 40.0)
        row = []
        for t in a.turns.split(","):
            turn, up = (float(x) for x in (t.split("/") + ["0"])[:2])
            row.append(ov.view([(tipped(p, turn, up, middle), f, c) for p, f, c in parts], 0.0, (size[0] * 2, size[1] * 2), scale * 2, middle))
        rows.append(np.concatenate(row, 1))
    image = Image.fromarray(np.concatenate(rows, 0).clip(0, 255).astype(np.uint8))
    image = image.resize((image.width // 2, image.height // 2), Image.LANCZOS)
    if image.width > 1190:
        image = image.resize((1190, image.height * 1190 // image.width), Image.LANCZOS)
    image.save(a.out, quality=90)


if __name__ == "__main__":
    main()
