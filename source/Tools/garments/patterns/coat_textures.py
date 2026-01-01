"""The wool coat's textures, drawn from its pattern (patterns/coat.py --npz): the seams sunk in, a row of stitches along every free edge, the hem, the darts, buttonholes, horn
buttons, and the shade the collar, the lapels, the flaps and the belt throw on what is under them. The weave and the blotches are own_garments_textures.py's.

  python coat_textures.py <folder of coat.py --npz> <out folder>

Writes WoolCoat_{normal,mask,ao}.png (one layout for every body; the wearer's two sides share it) and WoolCoat_weave_{normal,variation}.png, the wool itself: a tile of WOOL_CM
(own_garments.json: DetailTiling = the layout's cm a side, printed here, over WOOL_CM), which the commandlet takes in place of the weave the other garments share."""
import os
import sys

import numpy as np
from scipy import ndimage
from scipy.spatial import cKDTree

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import own_garments_textures as ot                            # noqa: E402

SIZE = ot.SIZE
WOOL_CM = 16.0


def draw(lines, size_cm):
    """Per pixel the distance (cm) to the nearest of these lines and the place along it"""
    at, along = [], []
    for t in lines:
        p = np.asarray(t, float) * SIZE
        d = np.concatenate([[0], np.cumsum(np.linalg.norm(np.diff(p, axis=0), axis=1))])
        s = np.arange(0, max(d[-1], 1e-3), 0.5)
        at.append(np.stack([np.interp(s, d, p[:, 0]), np.interp(s, d, p[:, 1])], 1))
        along.append(s * size_cm / SIZE + 100.0 * len(at))
    at, along = np.concatenate(at), np.concatenate(along)
    y, x = np.mgrid[0:SIZE, 0:SIZE]
    d, i = cKDTree(at).query(np.stack([x.ravel() + 0.5, y.ravel() + 0.5], 1), workers=4, distance_upper_bound=8.0 * SIZE / size_cm)
    return (np.where(np.isfinite(d), d, 1e3) * size_cm / SIZE).reshape(SIZE, SIZE), along[np.minimum(i, len(along) - 1)].reshape(SIZE, SIZE)


def shade(V, N, F, piece, throws):
    """How much each point of the coat is in the shade of another piece over it (0..1): the cloth in front of it within a few cm"""
    a = np.linalg.norm(np.cross(V[F[:, 1]] - V[F[:, 0]], V[F[:, 2]] - V[F[:, 0]]), axis=1) / 6.0
    area = np.zeros(len(V))
    for k in range(3):
        np.add.at(area, F[:, k], a)
    d, i = cKDTree(V).query(V, k=96, distance_upper_bound=4.0, workers=4)
    ok = np.isfinite(d) & (d > 0.05)
    i = np.minimum(i, len(V) - 1)
    ok &= (piece[i] != piece[:, None]) & throws[piece[i]]
    to = V[i] - V[:, None]
    up = np.einsum("ijk,ik->ij", to, N) / np.maximum(d, 1e-6)
    solid = area[i] * np.clip(up, 0, 1) / (np.pi * (d ** 2 + 0.15))
    return np.clip((solid * ok * (1.0 - np.clip(d / 4.0, 0, 1))).sum(1), 0, 1)


def wool(out, size=1024):
    """Brushed wool: fibres of a few millimetres lying mostly one way, in tufts, some lighter and some darker than the next. No thread count: a twill of 0.9 mm threads was gone at
    arm's length but for the places where it beat against the pixels (stripes that crawl), and the coat looked like clay"""
    rng = np.random.default_rng(11)
    cm = WOOL_CM / size
    fy, fx = np.fft.fftfreq(size, cm)[:, None], np.fft.fftfreq(size, cm)[None]             # cycles per cm

    def grain(angle, long, thin):
        """Noise drawn out long cm along the angle, thin cm across; tiles"""
        c, d = np.cos(angle), np.sin(angle)
        along, over = fx * c + fy * d, -fx * d + fy * c
        n = np.real(np.fft.ifft2(np.fft.fft2(rng.standard_normal((size, size))) * np.exp(-2.0 * np.pi ** 2 * ((along * long) ** 2 + (over * thin) ** 2))))
        return n / n.std()
    # (the nap is brushed down the cloth, v: fibres within 40 degrees of it, the later ones over the earlier)
    height, tone = np.zeros((size, size)), np.zeros((size, size))
    for angle in np.radians(90.0 + np.array([-38.0, 24.0, -14.0, 36.0, -25.0, 9.0, -4.0])):
        lay = grain(angle + 0.12 * rng.standard_normal(), 0.13, 0.013)
        on = ot.smooth((lay - 0.55) / 0.5)
        shade = grain(angle, 0.22, 0.02)
        height = height * (1.0 - on) + on * (0.55 * height + 0.45 + 0.30 * np.clip(lay - 0.55, 0, 2))
        tone = tone * (1.0 - on) + on * shade
    height = (height - height.mean()) / height.std()
    tufts = grain(np.radians(83.0), 0.11, 0.055) + 0.5 * grain(np.radians(100.0), 0.17, 0.08)
    tufts /= tufts.std()
    h = 0.0040 * height + 0.0062 * tufts
    ot.save(os.path.join(out, "WoolCoat_weave_normal.png"), ot.normal_of(h, cm) * 0.5 + 0.5)
    v = 0.5 + 0.085 * tone + 0.050 * height + 0.030 * tufts
    ot.save(os.path.join(out, "WoolCoat_weave_variation.png"), np.stack([v] * 3, 2))
    n = ot.normal_of(h, cm)
    print("wool: slope", round(float(np.hypot(n[..., 0], n[..., 1]).std()), 3), "tone", round(float(v.std()), 3))


def main():
    folder, out = sys.argv[1:3]
    os.makedirs(out, exist_ok=True)
    d = np.load(os.path.join(folder, "WoolCoat_f_med_nrw.npz"), allow_pickle=True)
    cm = float(d["uv_cm"])
    pixel = cm / SIZE
    T, outer = d["T"].astype(np.float64), int(d["outer"])
    F = d["F"][(d["F"] < outer).all(1)].astype(np.int64)
    piece = np.concatenate([d["sheet_of"], np.full(len(T) - outer, -1)])
    names = list(d["sheet_names"])
    of = {}
    for kind, t in zip(d["line_kinds"], np.split(d["line_points"], d["line_ends"][:-1])):
        of.setdefault(str(kind), []).append(t)
    # ---- the shade, and which pixels are cloth, which horn
    dark = shade(d["V"].astype(np.float64), d["N"].astype(np.float64) * np.where(np.isin(piece, [names.index(n) for n in ("lapel_l", "lapel_r", "collar")]), -1.0, 1.0)[:, None], d["F"].astype(np.int64), piece,
                 np.array([n not in ("front_l", "front_r", "back", "sleeve_l", "sleeve_r") for n in names] + [False]))
    horn = np.array([n.startswith("button") for n in names])[np.maximum(piece, 0)] & (piece >= 0)
    first = np.isin(piece, [k for k, n in enumerate(names) if n in ("front_l", "back", "sleeve_l", "lapel_l", "collar", "flap_l", "belt", "button_0")])
    mine = F[first[F].all(1)]
    field, seen = np.zeros((SIZE, SIZE, 2)), np.zeros((SIZE, SIZE), np.uint8)
    ot.raster(T * SIZE, mine, np.stack([dark, horn], 1).astype(np.float64), field, seen)
    field = ot.spread(field, seen)
    dark, horn = ndimage.gaussian_filter(field[..., 0], 3.0), field[..., 1] > 0.5
    # ---- the needlework
    step = lambda x, at, soft: 1.0 - ot.smooth((x - at) / soft + 0.5)
    h, thread, groove = np.zeros((SIZE, SIZE)), np.zeros((SIZE, SIZE)), np.zeros((SIZE, SIZE))
    line = {k: draw(v, cm) for k, v in of.items() if k != "button"}
    d_edge, a_edge = line["edge"]
    h += 0.05 * step(d_edge, 0.72, 0.5) - 0.045 * np.exp(-((d_edge - 0.70) / 0.13) ** 2)
    thread += ot.stitches(d_edge, a_edge, 0.70, 0.42, 0.16, 0.075)
    d_seam, a_seam = line["seam"]
    # (the seam down the middle of the back: the wearer's two sides share the texture there, mirrored, so the two tangents that meet in it are opposite, and the engine's pass that makes
    # them anew each frame adds them up to next to nothing, a direction of chance per row: a groove came out as a dashed line, dark and bright in turns. It is a drawn line instead)
    _, one, many = np.unique(np.round(np.concatenate([d["V"][:outer] * 1e3, T[:outer] * 1e5], 1)).astype(np.int64), axis=0, return_index=True, return_counts=True)
    one = one[(many > 1) & (d["V"][one, 1] < 0) & (np.abs(d["V"][one, 0]) < 0.5) & np.isin(piece[one], [i for i, n in enumerate(names) if n == "back"])]
    middle = T[one[np.argsort(T[one, 1])]]
    # (down to the vent, whose edge begins there)
    middle = middle[middle[:, 1] <= min([e[:, 1].min() for e in of["edge"] if np.abs(e[:, 0] - middle[0, 0]).max() < 0.01], default=1.0)]
    d_middle, _ = draw([middle], cm)
    whole = np.where(d_middle < d_seam + 0.02, 0.15, 1.0)
    h += whole * (0.035 * np.exp(-((d_seam - 0.55) / 0.45) ** 2) - 0.10 * np.exp(-(d_seam / 0.11) ** 2))
    groove += 0.55 * np.exp(-(d_seam / 0.16) ** 2)
    d_dart, _ = line["dart"]
    h += 0.02 * np.exp(-((d_dart - 0.45) / 0.35) ** 2) - 0.07 * np.exp(-(d_dart / 0.10) ** 2)
    groove += 0.40 * np.exp(-(d_dart / 0.14) ** 2)
    for kind, at in (("hem", 4.0), ("cuff", 3.2)):
        d_hem, a_hem = line[kind]
        # (a blind hem: no thread to see, the turned-in cloth's edge a soft step)
        h += 0.03 * step(d_hem, at, 0.9)
        if kind == "cuff":
            thread += ot.stitches(d_hem, a_hem, at, 0.42, 0.16, 0.075)
            h -= 0.03 * np.exp(-((d_hem - at) / 0.13) ** 2)
    pucker = np.sin(a_edge * 2 * np.pi / 2.1 + 1.3 * np.sin(a_edge * 0.7)) * np.exp(-((d_edge - 0.8) / 0.6) ** 2) + 0.8 * np.sin(a_seam * 2 * np.pi / 2.6 + 1.1 * np.sin(a_seam * 0.6)) * np.exp(-(d_seam / 0.8) ** 2) * whole
    h += 0.008 * pucker
    # ---- the buttonholes (on the front: three by the edge; one in the lapel), cut and worked round with thread; the buttons' four holes and their thread
    y, x = np.mgrid[0:SIZE, 0:SIZE] * pixel
    boxes = {n: b for n, b in zip(d["box_names"], d["boxes"])}
    fx, fy = boxes["front_l"][:2]
    holes = [(p[0] * cm, p[1] * cm, 0.0) for p in d["hole_points"]] + [(boxes["lapel_l"][0] + 0.80 * boxes["lapel_l"][2], boxes["lapel_l"][1] + 2.6, 0.25)]
    for cx, cy, turn in holes:
        u, v = (x - cx) * np.cos(turn) + (y - cy) * np.sin(turn), -(x - cx) * np.sin(turn) + (y - cy) * np.cos(turn)
        far = np.hypot(np.maximum(np.abs(u) - 1.0, 0), v)
        rib = 0.75 + 0.25 * np.cos(u * 2 * np.pi / 0.16)
        band = np.exp(-((far - 0.17) / 0.09) ** 2)
        thread = np.maximum(thread, band * rib)
        h += 0.03 * band * rib - 0.09 * np.exp(-(far / 0.06) ** 2)
        groove += 0.8 * np.exp(-(far / 0.07) ** 2)
    bx, by = (np.array(of["button"][0][0]) * cm)
    r = np.hypot(x - bx, y - by)
    four = np.min([np.hypot(x - bx - sx * 0.21, y - by - sy * 0.21) for sx in (-1, 1) for sy in (-1, 1)], 0)
    grain = 0.5 + 0.5 * np.sin(14 * (x - bx) + 3 * np.sin(5 * (y - by)))
    h = np.where(horn, -0.10 * step(four, 0.12, 0.05) + 0.004 * grain, h)
    sewn = np.maximum(np.exp(-((np.abs(x - bx) - 0.21) / 0.05) ** 2) * (np.abs(y - by) < 0.24), 0) * horn
    thread = np.where(horn, sewn, np.clip(thread, 0, 1))
    groove = np.where(horn, 0.7 * step(four, 0.13, 0.06), groove)
    h += 0.030 * thread
    ot.save(os.path.join(out, "WoolCoat_normal.png"), ot.normal_of(h, pixel) * 0.5 + 0.5)
    small = lambda a: a.reshape(SIZE // 2, 2, SIZE // 2, 2).mean((1, 3))
    # (Color 2: the buttons and the thread that is meant to be seen, the buttonholes')
    second = np.clip(horn.astype(float), 0, 1)
    second = np.maximum(second, 0.38 * np.exp(-(d_middle / 0.09) ** 2) * ~horn)
    zero = np.zeros((SIZE // 2, SIZE // 2))
    ot.save(os.path.join(out, "WoolCoat_mask.png"), np.stack([zero, small(second), zero], 2))
    # (a third of the shade: what lies over the cloth throws its own shadow in the game, the drawn one stayed on it like a stain)
    occlusion = (1.0 - 0.33 * dark) * (1.0 - np.clip(groove, 0, 0.75))
    rough = np.where(horn, 0.34 + 0.08 * grain, 0.92 - 0.10 * thread)
    ot.save(os.path.join(out, "WoolCoat_ao.png"), np.stack([small(occlusion), small(rough), zero], 2))
    wool(out)
    ot.weave(out)
    ot.macro(out)
    print("the middle seam: points", len(middle), "u %.4f to %.4f, v %.3f to %.3f" % (middle[:, 0].min(), middle[:, 0].max(), middle[:, 1].min(), middle[:, 1].max()))
    print("cm a side", cm, "pixels a cm", round(1 / pixel, 1), "shade", [round(float(q), 2) for q in np.percentile(dark[seen > 0], (5, 50, 95, 99.5))])


if __name__ == "__main__":
    main()
