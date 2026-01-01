"""Textured pictures of the skirt and the dress without the engine: normal map, second colour, occlusion and the weave, lit by one lamp and a sky.

  python patterns/refine_view.py <folder> <textures> <out.jpg> [--views front,side,back,bust,neck,waist,hem,arm] [--look Terracotta] SwingDress_f_med_nrw ...

The dummy is never undressed: of the skin only what the garment leaves outside is drawn, and under a skirt nothing above its waistband."""
import argparse
import json
import os

import numpy as np
from numba import njit
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
# name: (turn, height share or None, share across, cm to the picture's height)
VIEWS = {"front": (0.0, None, 0.0, None), "quarter": (0.7, None, 0.0, None), "side": (np.pi / 2, None, 0.0, None), "back": (np.pi, None, 0.0, None),
         "bust": (0.0, 0.80, 0.0, 34.0), "bustq": (0.8, 0.80, 0.0, 34.0), "arm": (1.35, 0.80, 0.0, 30.0), "strap": (0.8, 0.93, 0.0, 14.0), "neck": (0.15, 0.93, 0.0, 20.0), "nape": (np.pi, 0.90, 0.0, 24.0),
         "waist": (0.25, 0.96, 0.0, 20.0), "waistback": (np.pi, 0.95, 0.0, 16.0), "hem": (0.2, 0.06, 0.0, 16.0)}


@njit(cache=True)
def draw(p, tris, uv, n, tan, kind, depth, out_uv, out_n, out_t, out_kind, bias):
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
                    out_kind[y, x] = kind
                    for ch in range(2):
                        out_uv[y, x, ch] = u * uv[tris[t, 0], ch] + v * uv[tris[t, 1], ch] + k * uv[tris[t, 2], ch]
                    for ch in range(3):
                        out_n[y, x, ch] = u * n[tris[t, 0], ch] + v * n[tris[t, 1], ch] + k * n[tris[t, 2], ch]
                        out_t[y, x, ch] = tan[t, ch]


def unit(x):
    return x / np.maximum(np.linalg.norm(x, axis=-1, keepdims=True), 1e-9)


def normals(p, t):
    n = np.zeros_like(p)
    f = np.cross(p[t[:, 2]] - p[t[:, 0]], p[t[:, 1]] - p[t[:, 0]])
    for k in range(3):
        np.add.at(n, t[:, k], f)
    return unit(n)


def sample(image, uv):
    h, w = image.shape[:2]
    x, y = (uv[..., 0] % 1.0) * w - 0.5, (uv[..., 1] % 1.0) * h - 0.5
    x0, y0 = np.floor(x).astype(int), np.floor(y).astype(int)
    fx, fy = (x - x0)[..., None], (y - y0)[..., None]
    g = lambda i, j: image[j % h, i % w]
    return (g(x0, y0) * (1 - fx) + g(x0 + 1, y0) * fx) * (1 - fy) + (g(x0, y0 + 1) * (1 - fx) + g(x0 + 1, y0 + 1) * fx) * fy


def view(d, tex, look, tiling, name, size, super_=2):
    turn, share, _, tall = VIEWS[name]
    V = d["V"].astype(float)
    top, low = V[:, 2].max(), V[:, 2].min()
    skirt = "FlaredSkirt" in tex["name"]
    middle, height = (0.5 * (top + low), (top - low) * 1.12) if share is None else (low + share * (top - low), tall)
    W, H = size[0] * super_, size[1] * super_
    scale = H / height
    c, s = np.cos(turn), np.sin(turn)
    turned = lambda p: np.stack([-(p[:, 0] * c - p[:, 1] * s), p[:, 2], p[:, 0] * s + p[:, 1] * c], 1)
    pixels = lambda q: np.stack([q[:, 0] * scale + W / 2, H / 2 - (q[:, 1] - middle) * scale, q[:, 2]], 1)
    depth, kind = np.full((H, W), -1e9), np.zeros((H, W), np.int64)
    uv, n, tan = np.zeros((H, W, 2)), np.zeros((H, W, 3)), np.zeros((H, W, 3))
    for part in ("body", "head"):
        p, t = d[part].astype(float), d[part + "_tris"].astype(np.int64)
        if part == "body":
            # (only skin the garment leaves outside: as its hidden-face map says; a skirt's wearer ends at the waistband)
            t = t[(d["skin"][t] > 0.25).all(1)]
        t = t[(p[t][:, :, 2] < (top - 3.0 if skirt else 1e9)).all(1)]
        if skirt and part == "head" or not len(t):
            continue
        p = p - normals(p, d[part + "_tris"].astype(np.int64)) * (0.0 if part == "head" else 0.8 * np.clip((0.9 - d["skin"]) / 0.8, 0, 1)[:, None])
        q = turned(p)
        draw(pixels(q), t, np.zeros((len(p), 2)), normals(q, t), np.zeros((len(t), 3)), 1, depth, uv, n, tan, kind, 0.0)
    q, t, T = turned(V), d["F"].astype(np.int64), d["T"].astype(float)
    qn = unit(turned(d["N"].astype(float)))
    e1, e2, a, b = q[t[:, 1]] - q[t[:, 0]], q[t[:, 2]] - q[t[:, 0]], T[t[:, 1]] - T[t[:, 0]], T[t[:, 2]] - T[t[:, 0]]
    det = a[:, 0] * b[:, 1] - b[:, 0] * a[:, 1]
    tangent = unit((e1 * b[:, 1:2] - e2 * a[:, 1:2]) * np.sign(det)[:, None])
    hand = np.sign(det)
    draw(pixels(q), t, T, qn, tangent, 2, depth, uv, n, tan, kind, 0.0)
    image = np.full((H, W, 3), 0.80)
    n = unit(n)
    cloth, body = kind == 2, kind == 1
    back = n[..., 2] < 0
    N = np.where(back[..., None], -n, n)
    m = sample(tex["normal"], uv) * 2 - 1
    detail = sample(tex["weave"], uv * tiling) * 2 - 1
    m[..., :2] += 0.45 * detail[..., :2]
    tan = unit(tan - N * (tan * N).sum(-1, keepdims=True))
    # (the green channel goes down the picture: the way V grows on the cloth. The strips are mirrored here and there, the engine's tangents say so)
    bit = np.cross(N, tan)
    way = np.zeros((H, W))
    gy, gx = np.gradient(uv[..., 1])
    way = np.sign(gx * bit[..., 0] - gy * bit[..., 1])
    way[way == 0] = 1
    wrinkled = unit(tan * m[..., :1] + bit * (m[..., 1:2] * way[..., None]) + N * m[..., 2:3])
    N = np.where(cloth[..., None], wrinkled, N)
    lamp, fill = unit(np.array([-0.55, 0.60, 0.62])), unit(np.array([0.7, 0.1, 0.6]))
    light = 0.95 * np.clip(N @ lamp, 0, 1) + 0.25 * np.clip(N @ fill, 0, 1) + 0.22 * (0.6 + 0.4 * N[..., 1])
    mask = sample(tex["mask"], uv)[..., 1:2]
    ao = sample(tex["ao"], uv)
    c1, c2 = (np.array(look[k]) for k in ("color1", "color2"))
    colour = c1 * (1 - mask) + c2 * mask
    half = unit(lamp + np.array([0, 0, 1.0]))
    shine = 0.05 * np.clip(N @ half, 0, 1) ** (2 + 60 * (1 - ao[..., 1:2])[..., 0]) + 0.05 * (1 - np.clip(N[..., 2], 0, 1)) ** 3
    lit = colour * light[..., None] * ao[..., :1] * (0.6 + 0.4 * ao[..., :1]) + shine[..., None] * ao[..., :1]
    lit = np.where(back[..., None], lit * 0.5, lit)
    image[cloth] = lit[cloth]
    image[body] = (np.array([0.32, 0.32, 0.34]) * light[..., None])[body]
    # (a contact shadow: what lies close behind something nearer)
    for r in (2, 5, 11, 20):
        k = r * super_
        shade = np.zeros((H, W))
        for dy, dx in ((k, 0), (-k, 0), (0, k), (0, -k)):
            gap = np.roll(depth, (dy, dx), (0, 1)) - depth
            shade += np.clip((gap - 0.12) / 1.0, 0, 1) * (gap < 6.0)
        image *= np.where((kind > 0)[..., None], 1 - 0.075 * shade[..., None], 1.0)
    image = np.clip(image * 1.45, 0, 1) ** (1 / 2.2)
    image[kind == 0] = 0.90
    return image.reshape(size[1], super_, size[0], super_, 3).mean((1, 3))


def main():
    p = argparse.ArgumentParser()
    p.add_argument("folder"); p.add_argument("textures"); p.add_argument("out"); p.add_argument("names", nargs="+")
    p.add_argument("--views", default="front,side,back"); p.add_argument("--look", default=""); p.add_argument("--size", default="380x620")
    a = p.parse_args()
    designs = json.load(open(os.path.join(HERE, "..", "own_garments.json")))
    size = tuple(int(x) for x in a.size.split("x"))
    rows = []
    read = lambda f: np.asarray(Image.open(os.path.join(a.textures, f)).convert("RGB"), float) / 255.0
    for name in a.names:
        garment = name.split("_")[0]
        d = np.load(os.path.join(a.folder, name + ".npz"))
        tex = dict(name=garment, normal=read(garment + "_normal.png"), mask=read(garment + "_mask.png"), ao=read(garment + "_ao.png"), weave=read("weave_normal.png"))
        looks = designs[garment]["looks"]
        look = next((x for x in looks if x["name"] == a.look), looks[0])
        rows.append(np.concatenate([view(d, tex, look, designs[garment]["material"]["DetailTiling"], v, size) for v in a.views.split(",")], 1))
    wide = max(r.shape[1] for r in rows)
    rows = [np.pad(r, ((0, 0), (0, wide - r.shape[1]), (0, 0)), constant_values=0.9) for r in rows]
    Image.fromarray((np.concatenate(rows, 0) * 255).astype(np.uint8)).save(a.out, quality=90)


if __name__ == "__main__":
    main()
