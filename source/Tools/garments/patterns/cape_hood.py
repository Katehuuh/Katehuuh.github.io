"""The hood of the hooded cape (cape.py), worn down, and the toggle that closes the cape. Our own design.

The hood is one sheet: every column starts at the cape's neckline, falls behind the neck along the cape to the pouch's bottom, turns and comes back up to
the face edge (the rim), which lies round the neck as a cowl. It is laid out like that first (shape), cut a little larger than it lies (the rim most), and
let fall over the cape and the shoulders (blouse_cloth.simulate: gravity, bends, contact with itself)."""
import numpy as np
from scipy import ndimage
from scipy.spatial import cKDTree

import blouse_cloth
import own_garments as og

smooth = og.smooth
COLUMNS = 90              # of the hood: every second column of the neckline, from the left front edge round the nape to the right one
ROWS = 48
HOOD = {
    "deep": 23.5, "front": 1.0, "fall": 1.35,      # the pouch hangs this far down the back (cm, scaled), this far at the front edge, and how fast it gets less to the front
    "rim_behind": 7.0, "rim_front": 1.3,           # the rim stands this far off the cape behind / in front (cm)
    "rim_up": 1.0,                                  # ... and this far from the neckline, along the cape
    "turn": 2.0,                                    # the pouch's bottom is round: its radius (cm)
    "full": 1.06, "full_rim": 1.28, "long": 1.03,  # cut wider than it lies, at the seam and at the rim; and longer
    "lies": 0.55,                                   # off the cape under it (cm)
    "contact": 0.75,
    "bend": 0.05,
    "weight": 1.0,
}


class Under:
    """What the hood lies on, as a distance field (cm): the body and the cape over it"""

    def __init__(self, solid, points, normals, top):
        h = og.VOXEL
        x, y, z = np.arange(-34.0, 34.01, h), np.arange(-34.0, 26.01, h), np.arange(top - 46.0, top + 15.0, h)
        g = np.stack(np.meshgrid(x, y, z, indexing="ij"), -1).reshape(-1, 3)
        d, i = cKDTree(points).query(g, k=4, workers=2)
        w = 1.0 / (d + 0.05)
        w /= w.sum(1, keepdims=True)
        side = np.einsum("ij,ij->i", g - (points[i] * w[..., None]).sum(1), (normals[i] * w[..., None]).sum(1))
        cape = np.where(np.abs(side) < d[:, 0], np.where(side < 0, -d[:, 0], d[:, 0]), side)
        # (over the neckline's edge there is no cape: only what lies right under the sheet counts as covered by it)
        both = np.minimum(np.where((side < 0) & (d[:, 0] > 4.0), 9.0, cape), solid.full(g))
        self.values = ndimage.gaussian_filter(both.reshape(len(x), len(y), len(z)), 0.8)
        self.origin, self.h = np.array([x[0], y[0], z[0]]), h


def columns():
    return (46 + 2 * np.arange(COLUMNS)) % og.N


def shape(P, normal, ids, scale):
    """The hood as laid out: rows x columns x 3, and for every point the row of the cape under it"""
    out, under = np.zeros((ROWS + 1, COLUMNS, 3)), np.zeros((ROWS + 1, COLUMNS))
    N3 = np.zeros_like(P)
    N3[ids >= 0] = normal[ids[ids >= 0]]
    known = (ids >= 0).astype(float)[..., None]
    N3 = ndimage.gaussian_filter(N3 * known, (2.0, 4.0, 0), mode=("nearest", "wrap", "nearest"))
    N3 /= np.maximum(np.linalg.norm(N3, axis=2, keepdims=True), 1e-9)
    for j, c in enumerate(columns()):
        phi = (c - 135) * 2.0 * np.pi / og.N
        back = (0.5 * (1.0 + np.cos(phi))) ** HOOD["fall"]
        deep = (HOOD["front"] + (HOOD["deep"] - HOOD["front"]) * back) * scale
        line = P[:, c]
        d = np.concatenate([[0.0], np.cumsum(np.linalg.norm(np.diff(line, axis=0), axis=1))])
        at = lambda s: np.stack([np.interp(s, d, line[:, k]) for k in range(3)], -1)
        up = lambda s: np.stack([np.interp(s, d, N3[:, c, k]) for k in range(3)], -1)
        lies = HOOD["lies"]
        turn = HOOD["turn"] * (0.35 + 0.65 * back) * min(deep / 6.0, 1.0)
        rim = HOOD["rim_front"] + (HOOD["rim_behind"] - HOOD["rim_front"]) * back
        top = HOOD["rim_up"] * min(deep / 6.0, 1.0)
        s1 = np.linspace(0.0, deep, 60)
        roll = 1.3 * np.minimum(deep / 6.0, 1.0) * np.exp(-((s1 - 1.4) / 1.3) ** 2) * smooth(s1 / 0.8)
        o1 = 0.1 + (lies - 0.1) * smooth(s1 / 0.8) + roll
        a = np.linspace(0.0, np.pi, 14)[1:-1]
        s2, o2 = deep + turn * np.sin(a), lies + turn * (1.0 - np.cos(a))
        s3 = np.linspace(deep, top, 60)
        k = (deep - s3) / max(deep - top, 1e-6)
        o3 = lies + 2 * turn + (rim - lies - 2 * turn) * smooth(k) + 0.8 * back * np.sin(np.pi * k)
        s, o = np.concatenate([s1, s2, s3]), np.concatenate([o1, o2, o3])
        path = at(s) + up(s) * o[:, None]
        e = np.concatenate([[0.0], np.cumsum(np.linalg.norm(np.diff(path, axis=0), axis=1))])
        t = np.linspace(0.0, e[-1], ROWS + 1)
        out[:, j] = np.stack([np.interp(t, e, path[:, k]) for k in range(3)], 1)
        under[:, j] = np.interp(np.interp(t, e, s), d, np.arange(len(line)))
    out[1:] = ndimage.gaussian_filter(out, (0.8, 1.2, 0), mode="nearest")[1:]
    return out, under


def design(g, solid, normal):
    """g: the draped cape (P, ids, scale); normal: per cape point. Returns the hood's points, their pattern (wide, tall) and the cape's row under each"""
    H, under = shape(g.P, normal, g.ids, g.scale)
    rows, n = ROWS + 1, COLUMNS
    ids = np.arange(rows * n).reshape(rows, n)
    v = np.linspace(0.0, 1.0, rows)[:, None]
    full = 1.0 + (HOOD["full"] - 1.0) * smooth(v / 0.1) + (HOOD["full_rim"] - HOOD["full"]) * smooth((v - 0.35) / 0.5)
    length = lambda a, b: np.linalg.norm(H[b] - H[a], axis=-1)
    L = [[], [], [], [], []]

    def link(a, b, more, k):
        a, b = a.ravel(), b.ravel()
        r = np.linalg.norm(H.reshape(-1, 3)[a] - H.reshape(-1, 3)[b], axis=1)
        for x, y in zip(L, (a, b, r, r * np.broadcast_to(more, (len(a),) if np.ndim(more) == 0 else more.shape).ravel(), np.full(len(a), k))):
            x.append(y)
    link(ids[:, :-1], ids[:, 1:], np.broadcast_to(full, (rows, n - 1)), 1.0)
    link(ids[:-1], ids[1:], np.full((rows - 1, n), HOOD["long"]), 1.0)
    mid = np.broadcast_to(0.5 * (0.5 * (full[1:] + full[:-1]) + HOOD["long"]), (rows - 1, n - 1))
    link(ids[:-1, :-1], ids[1:, 1:], mid, 0.3)
    link(ids[:-1, 1:], ids[1:, :-1], mid, 0.3)
    B = [[], [], [], []]
    for step, k in ((1, HOOD["bend"]), (2, HOOD["bend"] * 0.24), (3, HOOD["bend"] * 0.08)):
        for a, b, c in ((ids[:, :-2 * step], ids[:, step:-step], ids[:, 2 * step:]), (ids[:-2 * step], ids[step:-step], ids[2 * step:])):
            for x, y in zip(B, (a.ravel(), b.ravel(), c.ravel(), np.full(a.size, k))):
                x.append(y)
    have = g.ids >= 0
    field = Under(solid, g.P[have], normal[g.ids[have]], solid.top)
    held = np.zeros((rows, n), bool)
    held[:2] = True
    out = blouse_cloth.simulate(H.reshape(-1, 3), held.ravel(), [np.concatenate(x) for x in L], [np.concatenate(x) for x in B], (field.values, field.origin, field.h),
                                (dict(steps=500, grow=250, iters=10, gravity=0.004 * HOOD["weight"], damping=0.97), dict(steps=700, iters=12, gravity=0.010 * HOOD["weight"], damping=0.97),
                                 dict(steps=300, iters=14, gravity=0.006 * HOOD["weight"], damping=0.90)), thickness=HOOD["lies"], contact=HOOD["contact"])
    return out.reshape(rows, n, 3), H, under

