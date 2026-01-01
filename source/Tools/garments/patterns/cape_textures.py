"""The hooded cape's textures, drawn from its pattern (patterns/cape.py --npz): the seams over the arms, down the back and along the hood sunk in between two
rows of stitches, a stitched band along the fronts, the hem and the hood's rim, two welted slits for the hands, the grain of the horn, and the shade the hood
and the toggle throw on the cape. The weave and the blotches are own_garments_textures.py's.

  python patterns/cape_textures.py <folder of cape.py --npz> <out folder>

Writes HoodedCape_{normal,mask,ao}.png: one layout for every body; the wearer's two sides share it."""
import os
import sys

import numpy as np
from scipy import ndimage

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [HERE, os.path.dirname(HERE)]
import coat_textures as ct                                    # noqa: E402
import own_garments_textures as ot                            # noqa: E402

SIZE = ot.SIZE
BAND = {"front_edge": 3.0, "front_hem": 2.8, "back_hem": 2.8, "hood_rim": 2.6}     # the stitched band along each free edge (cm)
SLIT = (0.50, 0.40, 16.0, 1.5)                                                     # the hands' slits: across the panel, down it (shares), long and wide (cm)


def main():
    folder, out = sys.argv[1:3]
    os.makedirs(out, exist_ok=True)
    d = np.load(os.path.join(folder, "HoodedCape_f_med_nrw.npz"))
    cm = float(d["uv_cm"])
    pixel = cm / SIZE
    V, N, T, F, piece = d["V"].astype(np.float64), d["N"].astype(np.float64), d["T"].astype(np.float64), d["F"].astype(np.int64), d["part"]
    names = [str(n) for n in d["part_names"]]
    k_of = {n: k for k, n in enumerate(names)}
    # ---- the shade: the hood over the cape, the hood's sides over its lining, the toggle over both
    throws = np.array([n in ("hood", "lining", "horn", "tab", "cord") for n in names])
    group = np.where(piece == k_of["lining"], k_of["hood"], piece)      # (the lining does not shade the cloth it is sewn to)
    dark = ct.shade(V, N, F, group, throws)
    main_part = F[(F < int(d["outer"])).all(1)]
    rest = F[(piece[F[:, 0]] >= k_of["lining"])]
    values = np.stack([dark, piece.astype(float)], 1)
    field, seen = np.zeros((SIZE, SIZE, 2)), np.zeros((SIZE, SIZE), np.uint8)
    ot.raster(T * SIZE, np.concatenate([main_part, rest]), values, field, seen)
    field = ot.spread(field, seen, 32)
    dark, what = ndimage.gaussian_filter(np.minimum(field[..., 0], 0.7), 9.0), np.rint(field[..., 1]).astype(int)
    on = lambda *n: np.isin(what, [k_of[x] for x in n])
    cloth, horn, leather, cord, lining = on("front", "back", "hood"), on("horn"), on("tab"), on("cord"), on("lining")
    # ---- the needlework
    step = lambda x, at, soft: 1.0 - ot.smooth((x - at) / soft + 0.5)
    h, thread, groove = np.zeros((SIZE, SIZE)), np.zeros((SIZE, SIZE)), np.zeros((SIZE, SIZE))
    line = {k[5:]: ct.draw([d[k]], cm) for k in d.files if k.startswith("line_") and not k.endswith(("_neck", "hood_seam", "hood_front"))}
    own = {"front": on("front"), "back": on("back"), "hood": on("hood"), "lining": lining}
    pucker = np.zeros((SIZE, SIZE))
    for name, (dist, along) in line.items():
        mine = own[name.split("_")[0]]
        if name in BAND:
            w = BAND[name]
            h += mine * (0.035 * step(dist, w, 0.35) - 0.03 * np.exp(-((dist - w + 0.25) / 0.14) ** 2) - 0.03 * np.exp(-((dist - 0.35) / 0.12) ** 2))
            thread += mine * (ot.stitches(dist, along, w - 0.25, 0.42, 0.16, 0.075) + ot.stitches(dist, along, 0.35, 0.42, 0.16, 0.075))
            wave = np.sin(along * 2 * np.pi / 2.3 + 1.4 * np.sin(along * 0.61))
            pucker += mine * wave * np.exp(-((dist - w) / 0.8) ** 2)
        elif name != "lining_rim":
            scale = 0.5 if name.startswith("lining") else 1.0
            h += mine * scale * (0.035 * np.exp(-((dist - 0.45) / 0.40) ** 2) - 0.10 * np.exp(-(dist / 0.11) ** 2))
            groove += mine * 0.55 * np.exp(-(dist / 0.17) ** 2)
            if scale == 1.0:
                thread += mine * ot.stitches(dist, along, 0.62, 0.42, 0.16, 0.075)
                pucker += mine * 0.8 * np.sin(along * 2 * np.pi / 2.7 + 1.1 * np.sin(along * 0.57)) * np.exp(-(dist / 0.9) ** 2)
    # ---- the slits for the hands: a welt either side of a cut, sewn round
    y, x = np.mgrid[0:SIZE, 0:SIZE] * pixel + 0.5 * pixel
    edge, seam = d["line_front_edge"] * cm, d["line_front_seam"] * cm
    r = int(SLIT[1] * (len(edge) - 1))
    a, b = edge[r] + (seam[r] - edge[r]) * SLIT[0], edge[-1] + (seam[-1] - edge[-1]) * SLIT[0]
    # (the panel's middle line bends out from the chord by the sector's round)
    way = (b - a) / np.linalg.norm(b - a)
    side = np.array([way[1], -way[0]])
    u, v = (x - a[0]) * way[0] + (y - a[1]) * way[1], (x - a[0]) * side[0] + (y - a[1]) * side[1]
    long, wide = SLIT[2], SLIT[3]
    box = np.maximum(np.maximum(-u, u - long), np.abs(v) - wide)       # (outside distance of the welts' box)
    near = on("front") & (box < 3.0)
    cut = np.hypot(np.maximum(np.maximum(-u, u - long), 0), v)
    h += near * (0.06 * step(box, 0.0, 0.16) - 0.05 * np.exp(-((box - 0.05) / 0.10) ** 2) - 0.16 * np.exp(-(cut / 0.13) ** 2) + 0.03 * np.exp(-((cut - 0.45) / 0.30) ** 2))
    thread += near * ot.stitches(np.abs(box + 0.22), np.where(np.abs(v) > wide - 0.4, u, v), 0.0, 0.42, 0.16, 0.075)
    groove += near * (0.8 * np.exp(-(cut / 0.15) ** 2) + 0.35 * np.exp(-((box - 0.05) / 0.16) ** 2))
    pucker += near * np.sin(u * 2 * np.pi / 2.4) * np.exp(-((box - 0.5) / 0.7) ** 2)
    h += 0.008 * pucker
    # ---- horn, leather, cord
    cx, cy = d["layout_horn"] if "layout_horn" in d.files else (0.0, 0.0)
    grain = 0.5 + 0.5 * np.sin(9.0 * (y - cy) + 2.2 * np.sin(1.7 * (x - cx)) + 0.8 * np.sin(6.0 * (x - cx)))
    h = np.where(horn, 0.004 * grain, h)
    ty, tx = y - cy - 4.0, x - cx                                     # (the tab lies 4 cm under the horn: 3 cm long, 2.1 wide)
    rim = np.minimum(np.minimum(ty, 2.1 - ty), np.minimum(tx, 3.0 - tx))
    pebble = ndimage.gaussian_filter(np.random.default_rng(9).standard_normal((SIZE, SIZE)), 1.6)
    h = np.where(leather, 0.006 * pebble / pebble.std() - 0.02 * np.exp(-((rim - 0.28) / 0.06) ** 2), h)
    thread = np.where(leather, ot.stitches(rim, tx + ty, 0.28, 0.30, 0.12, 0.06), np.where(horn | cord | lining, 0.0, np.clip(thread, 0, 1)))
    h = np.where(cord, 0.05 * np.sin((x - cx) * 2 * np.pi / 0.42 + (y - cy) * 6.6), h)
    groove = np.where(horn | leather | cord, 0.0, groove)
    h += 0.030 * thread
    ot.save(os.path.join(out, "HoodedCape_normal.png"), ot.normal_of(h, pixel) * 0.5 + 0.5)
    small = lambda q: q.reshape(SIZE // 2, 2, SIZE // 2, 2).mean((1, 3))
    zero = np.zeros((SIZE // 2, SIZE // 2))
    ot.save(os.path.join(out, "HoodedCape_mask.png"), np.stack([zero, small((horn | leather | cord | lining).astype(float)), zero], 2))
    occlusion = (1.0 - 0.75 * dark) * (1.0 - np.clip(groove, 0, 0.75))
    rough = np.where(horn, 0.32 + 0.10 * grain, np.where(leather, 0.55, np.where(lining, 0.72, 0.92 - 0.10 * thread)))
    ot.save(os.path.join(out, "HoodedCape_ao.png"), np.stack([small(occlusion), small(rough), zero], 2))
    ot.weave(out)
    ot.macro(out)
    print("cm a side", round(cm, 1), "pixels a cm", round(1 / pixel, 1), "covered", round(float((seen > 0).mean()), 2), "shade", [round(float(q), 2) for q in np.percentile(dark[seen > 0], (5, 50, 95, 99.5))],
          "slit", a.round(1), b.round(1))


if __name__ == "__main__":
    main()
