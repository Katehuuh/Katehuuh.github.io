"""Pictures of what pleats.py made (--npz), without the engine: the skirt with its textures on a grey dummy, cut off above the waistband and at the knees.

  python pleats_view.py <folder> <textures> <out.jpg> <type,type,..> [--turns 0,90,180] [--look 0] [--near] [--dump <folder of dumps>]"""
import argparse
import json
import os

import numpy as np
from numba import njit
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))


@njit(cache=True)
def raster(p, tris, attributes, out, depth, which, tag):
    h, w = depth.shape
    for t in range(len(tris)):
        a, b, c = p[tris[t, 0]], p[tris[t, 1]], p[tris[t, 2]]
        area = (b[0] - a[0]) * (c[1] - a[1]) - (c[0] - a[0]) * (b[1] - a[1])
        if abs(area) < 1e-12:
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
                    which[y, x] = tag
                    for ch in range(attributes.shape[1]):
                        out[y, x, ch] = u * attributes[tris[t, 0], ch] + v * attributes[tris[t, 1], ch] + k * attributes[tris[t, 2], ch]


def normals(p, t):
    n = np.zeros_like(p)
    f = np.cross(p[t[:, 2]] - p[t[:, 0]], p[t[:, 1]] - p[t[:, 0]])
    for k in range(3):
        np.add.at(n, t[:, k], f)
    return n / np.maximum(np.linalg.norm(n, axis=1, keepdims=True), 1e-9)


def sample(image, uv):
    n = image.shape[0]
    x, y = np.mod(uv[..., 0], 1.0) * n - 0.5, np.clip(uv[..., 1], 0, 1) * n - 0.5
    x0, y0 = np.floor(x).astype(int), np.floor(y).astype(int)
    fx, fy = (x - x0)[..., None], (y - y0)[..., None]
    at = lambda j, i: image[np.clip(j, 0, n - 1), i % n]
    return (at(y0, x0) * (1 - fx) + at(y0, x0 + 1) * fx) * (1 - fy) + (at(y0 + 1, x0) * (1 - fx) + at(y0 + 1, x0 + 1) * fx) * fy


def load(path):
    return np.asarray(Image.open(path)).astype(np.float64) / 255.0


def picture(d, textures, look, turn, middle, scale, size, extra=2, name="PleatedSkirt"):
    """One view: the dummy grey, the skirt with its mask, normal map and occlusion under one soft light and a little from the other side"""
    w, h = size[0] * extra, size[1] * extra
    s = scale * extra
    c, r = np.cos(turn), np.sin(turn)
    rotate = lambda p: np.stack([-(p[:, 0] * c - p[:, 1] * r), p[:, 2], p[:, 0] * r + p[:, 1] * c], 1)
    screen = lambda q: np.stack([q[:, 0] * s + w / 2, h / 2 - (q[:, 1] - middle) * s, q[:, 2]], 1)
    depth, which, buffer = np.full((h, w), -1e9), np.zeros((h, w), np.int64), np.zeros((h, w, 8))
    body, V = d["body"].astype(np.float64), d["V"].astype(np.float64)
    top = d["z"][0] + 2.5
    keep = (body[d["body_tris"]][..., 2] < top).all(1)
    arms = np.abs(body[d["body_tris"]][..., 0]).max(1) > np.abs(V[:, 0]).max() + 1.0
    tris = d["body_tris"][keep & ~arms]
    nb = rotate(normals(body, d["body_tris"].astype(np.int64)))
    raster(screen(rotate(body)), tris.astype(np.int64), np.concatenate([nb, np.zeros((len(body), 5))], 1), buffer, depth, which, 1)
    F, uv, N = d["F"].astype(np.int64), d["T"].astype(np.float64), d["N"].astype(np.float64)
    # (tangent frame per vertex, for the normal map)
    e1, e2 = V[F[:, 1]] - V[F[:, 0]], V[F[:, 2]] - V[F[:, 0]]
    t1, t2 = uv[F[:, 1]] - uv[F[:, 0]], uv[F[:, 2]] - uv[F[:, 0]]
    det = t1[:, 0] * t2[:, 1] - t2[:, 0] * t1[:, 1]
    tangent = (e1 * t2[:, 1:] - e2 * t1[:, 1:]) * np.sign(det)[:, None]
    T = np.zeros_like(V)
    for k in range(3):
        np.add.at(T, F[:, k], tangent / np.maximum(np.linalg.norm(tangent, axis=1, keepdims=True), 1e-9))
    attributes = np.concatenate([rotate(N), uv, rotate(T)], 1)
    second = int(d["second"])
    raster(screen(rotate(V)), F[:second], attributes, buffer, depth, which, 2)
    raster(screen(rotate(V)), F[second:], attributes, buffer, depth, which, 3)
    n = buffer[..., :3]
    n = n / np.maximum(np.linalg.norm(n, axis=2, keepdims=True), 1e-9)
    inside = n[..., 2] < 0
    n = np.where(inside[..., None], -n, n)
    cloth = which == 2
    mask, bump, ao = textures
    t = buffer[..., 5:8] - (buffer[..., 5:8] * n).sum(-1, keepdims=True) * n
    t = t / np.maximum(np.linalg.norm(t, axis=2, keepdims=True), 1e-9)
    b = np.cross(n, t)
    b = np.where((b[..., 1:2] > 0), -b, b)               # (the texture's v runs down the cloth)
    m = sample(bump, buffer[..., 3:5]) * 2 - 1
    n = np.where(cloth[..., None], m[..., :1] * t + m[..., 1:2] * b + m[..., 2:3] * n, n)
    n = n / np.maximum(np.linalg.norm(n, axis=2, keepdims=True), 1e-9)
    one, two = np.array(look["color1"]), np.array(look["color2"])
    g = np.where(cloth, sample(mask, buffer[..., 3:5])[..., 1], 1.0)[..., None]
    colour = one * (1 - g) + two * g
    colour = np.where((which == 1)[..., None], 0.32, colour)
    shade = np.where(cloth, sample(ao, buffer[..., 3:5])[..., 0], 1.0)[..., None]
    key = np.clip(n @ (np.array([-0.5, 0.45, 0.74]) / np.linalg.norm([0.5, 0.45, 0.74])), 0, 1)[..., None]
    rim = np.clip(n @ (np.array([0.85, 0.15, 0.5]) / np.linalg.norm([0.85, 0.15, 0.5])), 0, 1)[..., None]
    light = 0.95 * key + 0.28 * rim + 0.20 * shade
    # (a cheap contact shade: how much in front of a point lies what is beside it)
    near = np.zeros((h, w))
    for dy, dx in ((-4, -6), (-7, -9), (-3, -12), (-10, -3)):
        over = np.roll(depth, (-dy * extra // 2, -dx * extra // 2), (0, 1)) - depth
        near += np.clip((over - 0.25) / 0.8, 0, 1) * (over < 8.0)
    light = light * (1.0 - 0.14 * near[..., None])
    light = np.where((inside & (which > 1))[..., None], light * 0.5, light)
    image = np.where((which == 0)[..., None], 0.80, np.clip(colour * light, 0, 1))
    image = image.reshape(size[1], extra, size[0], extra, 3).mean((1, 3))
    return np.where(image < 0.0031308, 12.92 * image, 1.055 * image ** (1 / 2.4) - 0.055)


def main():
    p = argparse.ArgumentParser()
    p.add_argument("folder"); p.add_argument("textures"); p.add_argument("out"); p.add_argument("types")
    p.add_argument("--turns", default="0,90,180")
    p.add_argument("--look", default="0")
    p.add_argument("--scale", type=float, default=7.0)
    p.add_argument("--size", default="380,420")
    p.add_argument("--dz", type=float, default=0.0)
    a = p.parse_args()
    name = "PleatedSkirt"
    looks = json.load(open(os.path.join(HERE, "..", "own_garments.json")))[name]["looks"]
    textures = [load(os.path.join(a.textures, "%s_%s.png" % (name, k))) for k in ("mask", "normal", "ao")]
    size = tuple(int(x) for x in a.size.split(","))
    rows = []
    for kind in a.types.split(","):
        d = np.load(os.path.join(a.folder, "%s_%s.npz" % (name, kind)))
        d = {k: d[k] for k in d.files}
        middle = 0.5 * (d["z"][0] + d["z"][3]) - 1.0 + a.dz
        for look in a.look.split(","):
            rows.append(np.concatenate([picture(d, textures, looks[int(look)], np.radians(float(t)), middle, a.scale, size) for t in a.turns.split(",")], 1))
    Image.fromarray((np.concatenate(rows, 0).clip(0, 1) * 255 + 0.5).astype(np.uint8)).save(a.out, quality=90)


if __name__ == "__main__":
    main()
