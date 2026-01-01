"""The pleated skirt's textures (pleats.py's layout: eight pleats of cloth across the picture, the hem below, the waistband under it), and the tiling weave every own garment uses.

  python pleats_textures.py <out folder>          (or pleats.py --textures <out folder>)

The check is woven: two yarns in a 2/2 twill, so that where they cross both show thread by thread. Across, a fine double line down the middle of every face and of the folded-under half, none at the
pressed edges, which have to show by themselves:
a pleat that opens shows more of the same cloth (a dark band there, "pleated to the stripe", looked like holes in the skirt). Up the cloth the lines and a broad band.
"""
import os
import sys

import numpy as np
from scipy import ndimage

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import own_garments_textures as ot  # noqa: E402
import pleats as pl  # noqa: E402

SIZE = 2048
THREADS = 684           # across the picture (a multiple of the twill's four): 0.64 mm each


def stripes(t):
    """The order of the colours up the cloth in one repeat (0..1): 1 where the second yarn is"""
    t = np.mod(t, 1.0)
    broad = np.abs(t - 0.25) < 0.105
    fine = np.abs(np.abs(t - 0.75) - 0.042) < 0.016
    return (broad | fine).astype(np.float64)


def lines(t):
    """... and across it (t: 0 at the knife edge, 0.25 the inner fold, 0.75 the middle of the face one sees)"""
    t = np.mod(t, 0.5)
    return (np.abs(np.abs(t - 0.25) - 0.042) < 0.016).astype(np.float64)


def check(size, fine=3):
    """The share of the second yarn, thread by thread"""
    out = np.zeros((size, size))
    n = size * fine
    x = (np.arange(n) + 0.5) / n
    across = np.floor(x * THREADS).astype(int)
    cm = pl.PERIOD * pl.PER_PICTURE / THREADS
    y = (np.arange(n) + 0.5) / n * pl.SHEET
    down = np.floor(y / cm).astype(int)
    warp = lines((across + 0.5) / THREADS * pl.PER_PICTURE)
    # (the hem's edge on the ground's own colour, between a band and a double line)
    weft = stripes((pl.HEM_AT - (down + 0.5) * cm) / pl.PERIOD + 0.52)
    for j in range(0, n, fine):
        rows = down[j:j + fine][:, None]
        up = (across[None] + rows) % 4 < 2
        value = np.where(up, warp[None], weft[j:j + fine][:, None])
        out[j // fine] = value.reshape(fine, size, fine).mean((0, 2))
    return out


def draw(out):
    os.makedirs(out, exist_ok=True)
    n = SIZE
    u, y = np.meshgrid((np.arange(n) + 0.5) / n * pl.PER_PICTURE, (np.arange(n) + 0.5) / n * pl.SHEET)
    x = u * pl.PERIOD
    t = np.mod(u, 1.0)
    face = (1.0 - t) * pl.PERIOD                         # cm from the knife edge, on the face
    up = pl.HEM_AT - y                                   # cm over the hem's edge
    sheet = up > -0.4
    band = y - pl.BAND_AT                                # cm under the band's upper edge
    on_band = (~sheet) & (band < 5.35)
    sm = ot.smooth
    line = lambda d, w: np.exp(-(d / w) ** 2)
    h = np.zeros((n, n))
    thread = np.zeros((n, n))
    pucker = np.sin(x * 2 * np.pi / 1.37 + 1.3 * np.sin(x * 2 * np.pi / pl.PERIOD))
    # the pleats: stitched down close to the knife edge from the waistband to the release line, a bar at its end; the crease pressed in below
    sewn = sm((up - pl.RELEASE) / 0.12 + 0.5)
    at_edge = 0.34
    rng = np.random.default_rng(4)
    thread += sheet * sewn * (t > 0.5) * ot.stitches(face, y, at_edge, length=0.26, gap=0.11, width=0.055)
    h += sheet * sewn * (t > 0.5) * (-0.020 * line(face - at_edge, 0.16) + 0.004 * np.sin(y * 2 * np.pi / 0.74) * line(face - 0.62, 0.3))
    bar = sheet * (np.abs(up - pl.RELEASE - 0.06) < 0.10) * (t > 0.5) * sm((0.78 - face) / 0.06) * sm((face - 0.02) / 0.04)
    thread += bar * (0.6 + 0.4 * np.sin(x * 2 * np.pi / 0.085))
    # the pressed crease: the face rolls down into it, on the last 3 mm
    pressed = sheet * (1.0 - sewn)
    h -= pressed * 0.010 * (line(face, 0.10) * (t > 0.5) + line(t * pl.PERIOD, 0.10) * (t < 0.5))
    # (worn: long soft waves down the faces, none at the edges, and each pleat's own: no two hang or were pressed the same)
    cm = n / pl.SHEET
    waves = np.zeros((n, n))
    for wide, tall, high in ((0.9, 5.0, 0.030), (0.45, 1.6, 0.012)):
        some = ndimage.gaussian_filter(ndimage.zoom(rng.standard_normal((n // 8, n // 8)), 8, order=1, mode="grid-wrap", grid_mode=True), (tall * cm, wide * cm), mode=("nearest", "wrap"))
        waves += high * some / some.std()
    h += pressed * waves * sm((np.abs(((t - 0.25) % 1.0) - 0.375) * -1.0 + 0.375) * pl.PERIOD / 0.7)
    own = rng.uniform(-1.0, 1.0, pl.PER_PICTURE)
    own = (own - own.mean()) / np.abs(own - own.mean()).max()
    pleat = own[np.floor(u - 0.25).astype(int) % pl.PER_PICTURE] * sheet
    # the hem: turned up twice, stitched
    fold = 1.9
    h += sheet * (0.030 * (1.0 - sm((up - fold) / 0.14 + 0.5)) - 0.030 * line(up - fold - 0.06, 0.08) + 0.010 * pucker * line(up - fold, 0.6))
    thread += sheet * ot.stitches(up, x, fold - 0.18, length=0.27, gap=0.11, width=0.055)
    # the waistband: a row of stitches along both edges
    for at in (0.22, pl.BAND - 0.22):
        thread += on_band * ot.stitches(band, x, at, length=0.27, gap=0.11, width=0.055)
        h -= on_band * 0.018 * line(band - at, 0.15)
    h += on_band * 0.006 * pucker * (line(band - 0.5, 0.35) + line(band - pl.BAND + 0.5, 0.35))
    # the button: four holes
    plain = (~sheet) & ~on_band
    bx = np.minimum(x, pl.PERIOD * pl.PER_PICTURE - x)
    by = y - 47.3
    holes = np.zeros((n, n))
    for sx in (-0.13, 0.13):
        for sy in (-0.13, 0.13):
            holes += line(np.hypot(np.where(x < pl.PERIOD, x, x - pl.PERIOD * pl.PER_PICTURE) - sx, by - sy), 0.055)
    h -= plain * 0.10 * np.clip(holes, 0, 1)
    thread = np.clip(thread, 0, 1)
    h += 0.024 * thread
    pixel = pl.SHEET / n
    ot.save(os.path.join(out, pl.NAME + "_normal.png"), ot.normal_of(h, pixel) * 0.5 + 0.5)
    shut = sm((up - 2.0) / pl.RELEASE)
    beside = (t - 0.5) * pl.PERIOD
    # (the shadow the pleat before throws beside its edge, a little of the darker yarn: at arm's length it is what draws the pleats)
    second = np.where(plain, 1.0, check(n))
    second = np.where(sheet, np.maximum(second, 0.26 * (0.45 + 0.55 * shut) * np.where(beside > 0, np.exp(-beside / 0.24), 1.0) * (t > 0.42)), second)
    zero = np.zeros((n, n))
    ot.save(os.path.join(out, pl.NAME + "_mask.png"), np.stack([zero, second, zero], 2))
    # occlusion: the folded-under half is in the shade where the pleats are shut, less and less toward the hem
    inside = sm((0.5 - np.abs(t - 0.25) * 2.0) / 0.30)
    occlusion = 1.0 - sheet * (0.12 + 0.55 * shut) * inside
    # (beside the knife edge of the pleat before, which lies on the face's first third where the pleats are shut)
    occlusion -= sheet * (0.30 + 0.15 * shut) * np.where(beside > 0, np.exp(-beside / 0.28), 1.0 * (np.abs(t - 0.5) < 0.12)) * (t > 0.38)
    occlusion -= 0.30 * sheet * line(up - fold - 0.06, 0.12) + 0.25 * sheet * sewn * (t > 0.5) * line(face - at_edge, 0.10) + 0.8 * plain * np.clip(holes, 0, 1)
    occlusion -= 0.22 * on_band * (line(band - 0.22, 0.10) + line(band - pl.BAND + 0.22, 0.10))
    occlusion = occlusion * (1.0 + 0.045 * pleat) - 0.045 * sheet
    small = lambda a: a.reshape(n // 2, 2, n // 2, 2).mean((1, 3))
    zero = np.zeros((n // 2, n // 2))
    ot.save(os.path.join(out, pl.NAME + "_ao.png"), np.stack([small(np.clip(occlusion, 0.15, 1)), small(0.88 - 0.14 * thread - 0.35 * plain * (bx < 1.0)), zero], 2))
    # the shorts: plain jersey in the cloth's own ground colour (dark ones looked like holes wherever a thigh pressed them against the cloth)
    flat = np.ones((64, 64))
    ot.save(os.path.join(out, pl.NAME + "_under_normal.png"), np.stack([0.5 * flat, 0.5 * flat, flat], 2))
    ot.save(os.path.join(out, pl.NAME + "_under_mask.png"), np.stack([0 * flat, 0 * flat, 0 * flat], 2))
    ot.save(os.path.join(out, pl.NAME + "_under_ao.png"), np.stack([flat, 0.9 * flat, 0 * flat], 2))
    ot.weave(out)
    ot.macro(out)


if __name__ == "__main__":
    draw(sys.argv[1])
