"""The textures of the palazzo trousers, drawn from their pattern as own_garments_textures.py does for the skirt and the dress: seams, stitches, the waistband with its
belt loops, the fly, slanted front pockets, a dart and a welt pocket behind, the pressed creases, a braid down the side seams (Color 2), the hem.

  python palazzo_textures.py <folder of palazzo.py --npz> <out folder>

Needs numpy, pillow and numba. Reads PalazzoTrousers_f_med_nrw.npz (one layout for every body); writes the weave and the soft blotches too (the commandlet reads them
from the same folder)."""
import os
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))
import own_garments_textures as ot  # noqa: E402

NAME = "PalazzoTrousers"
SIZE = ot.SIZE
BAND_ROWS, HEM, BRAID = 4, 3.0, 0.9         # (BAND_ROWS: palazzo.py's; the hem's fold and half the braid's width, cm)
smooth = ot.smooth


def line(distance, width):
    return np.exp(-(distance / width) ** 2)


def main():
    folder, out = sys.argv[1:3]
    os.makedirs(out, exist_ok=True)
    d = np.load(os.path.join(folder, NAME + "_f_med_nrw.npz"))
    outer = int(d["outer"])
    pat, uv, tris, layout, rows_down = d["pat"][:outer], d["T"][:outer] * SIZE, d["F"], d["layout"], d["down"]
    tris = tris[(tris < outer).all(1)].astype(np.int64)
    pixel = float(d["uv_cm"]) / SIZE
    side, panel, x, down, hem = pat.T
    # (a panel's inner edge is the inseam and the centre seam, its outer one the side seam)
    last = (38, 34)
    row = np.searchsorted(rows_down, down - 1e-6).clip(0, len(rows_down) - 1)
    first_x = np.array([layout[int(p), r, 0, 0] for p, r in zip(panel, row)])
    last_x = np.array([layout[int(p), r, last[int(p)], 0] for p, r in zip(panel, row)])
    to_inner = np.where(panel == 0, x - first_x, last_x - x)
    to_side = np.where(panel == 0, last_x - x, x - first_x)
    outward = np.where(panel == 0, x, -x)            # from the crease toward the side seam
    values = np.stack([outward, down, hem, to_inner, to_side, side, panel], 1)
    field, seen = np.zeros((SIZE, SIZE, values.shape[1])), np.zeros((SIZE, SIZE), np.uint8)
    ot.raster(uv.astype(np.float64), tris, values.astype(np.float64), field, seen)
    field = ot.spread(field, seen)
    x, down, hem, to_inner, to_side, side, panel = (field[..., i] for i in range(7))
    back, left = panel < 0.5, side < 0.5
    band = float(rows_down[BAND_ROWS])
    under = down - band                              # below the waistband
    below = smooth(under / 0.4)
    thread = np.zeros_like(x)
    h = np.zeros_like(x)
    ao = np.zeros_like(x)

    # ---- the seams: the sides, the centre seam and the inseam, the waistband's; the hem's fold
    h -= 0.06 * line(to_side, 0.09) + 0.05 * line(to_inner, 0.09) + 0.05 * line(under - 0.06, 0.08)
    ao += 0.35 * line(to_side, 0.2) + 0.35 * line(to_inner, 0.2) + 0.45 * line(under - 0.1, 0.25)
    h += 0.035 * (1.0 - smooth((hem - HEM) / 0.16 + 0.5)) - 0.03 * line(hem - HEM - 0.05, 0.07)
    ao += 0.25 * line(hem - HEM - 0.05, 0.2)
    pucker = np.sin(x * 2 * np.pi / 1.7 + 1.3 * np.sin(x * 0.9))
    h += 0.010 * pucker * (line(hem - HEM, 0.7) + line(under - 0.5, 0.7))
    thread += ot.stitches(hem, x, HEM - 0.25) + ot.stitches(down, x, 0.35) + ot.stitches(-under, x, 0.25)

    # ---- the creases, pressed sharp: behind from under the seat, in front from the waistband
    crease = np.where(back, smooth((under - 12.0) / 10.0), smooth((under - 1.0) / 6.0))
    h += 0.055 * np.exp(-np.abs(x) / 0.35) * crease

    # ---- the braid over the side seam
    braid = np.where(under > 0, 1.0 - smooth((to_side - BRAID) / 0.10 + 0.5), 0.0)
    h += 0.035 * braid
    ao += 0.2 * line(to_side - BRAID - 0.05, 0.12) * (under > 0)

    # ---- in front: pockets cut aslant from the waistband to the side seam (their edge on top, stitched), the fly on the left (its J of stitches, its edge)
    front = (~back) & (under > 0)
    across, long = 4.6, 15.5
    t = np.clip(under / long, 0, 1)
    edge = (to_side - BRAID - across * (1.0 - t)) * (long / np.hypot(across, long))          # above zero: the front, over the pocket
    reach = front & (under < long)
    h += np.where(reach, 0.06 * smooth(edge / 0.14 + 0.5) - 0.07 * line(edge + 0.05, 0.07), np.where(front, 0.06 * (1 - smooth((under - long) / 3.0)), 0.0))
    ao += np.where(reach, 0.5 * line(edge + 0.08, 0.2), 0.0)
    thread += np.where(reach & (under > 0.3), ot.stitches(edge, under, 0.6), 0.0)
    wide, deep = 3.3, 12.5
    # (the J: straight down, then a quarter turn into the centre seam)
    turn = under - deep
    j = np.where(turn < 0, to_inner - wide, np.hypot(to_inner, np.maximum(turn, 0.0)) - wide)
    fly = front & left & (to_inner > 0) & (turn < wide + 0.3)
    along = np.where(turn < 0, under, deep + wide * np.arctan2(np.maximum(turn, 0), np.maximum(to_inner, 1e-3)))
    thread += np.where(fly, ot.stitches(j, along, 0.0), 0.0)
    h += np.where(fly & (j < 0), 0.03, 0.0) * smooth(-j / 0.25)
    # (a short bar of close stitches where the J ends)
    h += np.where(front & left, 0.05 * line(turn - wide + 0.35, 0.14) * (to_inner < 0.8), 0.0)

    # ---- behind: a dart from the waistband to a welt pocket
    dart, welt_at = 2.2, 6.6
    rear = back & (under > 0)
    h -= np.where(rear & (under < welt_at - 0.5), 0.06 * line(x - dart, 0.09), 0.0)
    ao += np.where(rear & (under < welt_at - 0.5), 0.3 * line(x - dart, 0.18), 0.0)
    a, b = np.abs(x - dart) - 6.2, np.abs(under - welt_at) - 0.55
    box = np.maximum(a, b)
    h += np.where(rear, 0.05 * (1.0 - smooth(box / 0.12 + 0.5)) - 0.05 * line(box - 0.06, 0.07), 0.0)
    h -= np.where(rear & (a < 0), 0.11 * line(under - welt_at + 0.5, 0.07), 0.0)
    ao += np.where(rear & (a < 0.1), 0.6 * line(under - welt_at + 0.52, 0.16), 0.0)

    # ---- on the waistband: belt loops (in front over the crease, behind beside the dart, at the centre back) and the button
    loops = np.full_like(x, 9.0)
    for mask, at in ((~back, np.abs(x - 1.5)), (back, np.abs(x - 9.5)), (back, to_inner)):
        loops = np.where(mask, np.minimum(loops, at), loops)
    tall = np.maximum(down - band - 0.55, 0.25 - down)
    loop = np.maximum(loops - 0.55, tall)
    h += 0.11 * (1.0 - smooth(loop / 0.14 + 0.5)) - 0.03 * line(loop - 0.1, 0.09)
    ao += 0.45 * line(loop - 0.1, 0.16)
    thread += np.where((loops < 0.5) & (tall < 0), ot.stitches(loops, down, 0.33, width=0.06), 0.0)
    button = np.where((~back) & left, np.hypot(to_inner - 1.5, down - 0.5 * band), 9.0)
    h += 0.16 * (1.0 - smooth((button - 0.78) / 0.12 + 0.5)) - 0.05 * (1.0 - smooth((button - 0.55) / 0.12 + 0.5)) - 0.03 * line(button - 0.92, 0.09)
    for hx, hy in ((-0.16, -0.16), (0.16, -0.16), (-0.16, 0.16), (0.16, 0.16)):
        h -= 0.08 * np.where((~back) & left, line(np.hypot(to_inner - 1.5 - hx, down - 0.5 * band - hy), 0.09), 0.0)
    ao += 0.5 * line(button - 0.92, 0.12)
    # (nothing of all this over a loop or the button)
    thread = np.clip(np.where((loop < 0.05) & (loops > 0.45) | (button < 0.95), 0.0, thread), 0, 1)
    h += 0.030 * thread
    ao += 0.25 * thread                              # (each stitch lies in its own small dent: on a light cloth nothing else shows it)

    ot.save(os.path.join(out, NAME + "_normal.png"), ot.normal_of(h, pixel) * 0.5 + 0.5)
    small = lambda v: v.reshape(SIZE // 2, 2, SIZE // 2, 2).mean((1, 3))
    zero = np.zeros((SIZE // 2, SIZE // 2))
    ot.save(os.path.join(out, NAME + "_mask.png"), np.stack([zero, small(np.maximum(braid, (button < 0.8).astype(float))), zero], 2))
    ot.save(os.path.join(out, NAME + "_ao.png"), np.stack([small(1.0 - np.clip(ao, 0, 0.6)), small(0.86 - 0.12 * thread - 0.30 * braid - 0.35 * (button < 0.8)), zero], 2))
    ot.weave(out)
    ot.macro(out)
    print("textures of %s: %.3f cm a pixel, the waistband %.1f cm, %.0f %% of the square used" % (NAME, pixel, band, 100.0 * seen.mean()))


if __name__ == "__main__":
    main()
