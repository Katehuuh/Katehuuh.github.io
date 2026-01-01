"""Pictures of what own_garments.py made (--npz), without the engine: the garment shaded over a flat grey body, from the front, the side and the back.

  python own_garments_view.py <folder> <out.png> FlaredSkirt_f_med_nrw [SwingDress_f_med_ovw ...]"""
import sys

import numpy as np
from numba import njit
from PIL import Image


@njit(cache=True)
def raster(p, tris, shade, image, depth):
    h, w = depth.shape
    for t in range(len(tris)):
        a, b, c = p[tris[t, 0]], p[tris[t, 1]], p[tris[t, 2]]
        area = (b[0] - a[0]) * (c[1] - a[1]) - (c[0] - a[0]) * (b[1] - a[1])
        if abs(area) < 1e-9:
            continue
        x0, x1 = max(int(min(a[0], b[0], c[0])), 0), min(int(max(a[0], b[0], c[0])) + 1, w - 1)
        y0, y1 = max(int(min(a[1], b[1], c[1])), 0), min(int(max(a[1], b[1], c[1])) + 1, h - 1)
        for y in range(y0, y1 + 1):
            for x in range(x0, x1 + 1):
                u = ((b[0] - x) * (c[1] - y) - (c[0] - x) * (b[1] - y)) / area
                v = ((c[0] - x) * (a[1] - y) - (a[0] - x) * (c[1] - y)) / area
                k = 1 - u - v
                if u < 0 or v < 0 or k < 0:
                    continue
                d = u * a[2] + v * b[2] + k * c[2]
                if d > depth[y, x]:
                    depth[y, x] = d
                    for ch in range(3):
                        image[y, x, ch] = u * shade[tris[t, 0], ch] + v * shade[tris[t, 1], ch] + k * shade[tris[t, 2], ch]


def normals(p, t):
    n = np.zeros_like(p)
    f = np.cross(p[t[:, 2]] - p[t[:, 0]], p[t[:, 1]] - p[t[:, 0]])
    for k in range(3):
        np.add.at(n, t[:, k], f)
    return n / np.maximum(np.linalg.norm(n, axis=1, keepdims=True), 1e-9)


def view(parts, turn, size=(420, 760), scale=4.6, middle=95.0):
    image = np.full((size[1], size[0], 3), 235.0)
    depth = np.full((size[1], size[0]), -1e9)
    c, s = np.cos(turn), np.sin(turn)
    for p, t, colour in parts:
        # (seen from +y at turn 0: the picture's right is -x)
        q = np.stack([-(p[:, 0] * c - p[:, 1] * s), p[:, 2], p[:, 0] * s + p[:, 1] * c], 1)
        n = normals(q, t)
        n[n[:, 2] < 0] *= 1.0
        light = np.clip(np.abs(n @ np.array([0.45, 0.55, 0.70])), 0, 1) * 0.8 + 0.2
        light = np.where(n[:, 2] < -0.05, light * 0.55, light)
        shade = light[:, None] * np.array(colour)[None]
        px = np.stack([q[:, 0] * scale + size[0] / 2, size[1] / 2 - (q[:, 1] - middle) * scale, q[:, 2]], 1)
        raster(px, t.astype(np.int64), shade.astype(np.float64), image, depth)
    return image


def main():
    folder, out = sys.argv[1:3]
    rows = []
    for name in sys.argv[3:]:
        d = np.load("%s/%s.npz" % (folder, name))
        parts = [(d["body"].astype(np.float64), d["body_tris"], (150, 150, 155)), (d["head"].astype(np.float64), d["head_tris"], (150, 150, 155)), (d["V"].astype(np.float64), d["F"], (70, 130, 150))]
        rows.append(np.concatenate([view(parts, a) for a in (0.0, 0.7, np.pi / 2, np.pi)], 1))
    Image.fromarray(np.concatenate(rows, 0).clip(0, 255).astype(np.uint8)).save(out)


if __name__ == "__main__":
    main()
