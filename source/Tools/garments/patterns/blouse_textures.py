"""The Bell Blouse's textures, drawn from its pattern (blouse.py): the small pleats of the gathers under the yoke, seams, the piping round the yoke, the neckline's binding, the
hems and every row of stitches as a normal map; where Color 2 goes (piping, binding, the sleeves' turned hems); roughness and occlusion. And the weave every own garment shares.

  python blouse_textures.py <folder of blouse.py --npz> <out folder> [round2|round3]

round3: the look before round 4 (a 1.7 cm hem with a faint step, a lower piping, gathers that end 1.4 to 4.2 cm under the yoke seam).

round2: the gathers drawn round the band as in round 2 (dark lines between small pleats; on the fan layout of that round they were smeared over the band). Without it the band's
gathers are the modelled ones, with half as high drawn pleats over them and no drawn shadow lines."""
import os
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [HERE, os.path.dirname(HERE)]
import own_garments_textures as ot

NAME = "BellBlouse"
SIZE = 2048
BINDING, PIPING, HEM, CUFF = 0.95, 0.30, 1.7, 2.6      # cm: the neckline's binding, the piping, the body's hem, the sleeves'
BAND = 0.25                                            # cm the band under the elbow is wider than its two rows of the pattern, on either side
smooth = ot.smooth


def gathers(x, down, seed=9, far=0.0):
    """The small pleats a gathered edge has: ridges about a centimetre wide, each with a width, a height and a length of its own.
    far: the share of them that run on as a shallow crease for 12 to 34 cm (round 4: the gathers no longer end a hand's width under the seam)"""
    rng = np.random.default_rng(seed)
    edges = np.cumsum(rng.uniform(0.75, 1.45, 260)) - 140.0
    k = np.clip(np.searchsorted(edges, x) - 1, 0, len(edges) - 2)
    t = (x - edges[k]) / (edges[k + 1] - edges[k])
    high, long = rng.uniform(0.6, 1.0, len(edges))[k], rng.uniform(1.4, 4.2, len(edges))[k]
    ridge = np.sin(np.pi * np.clip(t, 0, 1)) ** 0.8
    fade = np.exp(-(np.maximum(down, 0) / long) ** 1.5)
    short = fade
    if far > 0.0:
        # (drawn after the others, so that the short pleats stay the ones of round 3; the crease is relief only: the drawn shadow between pleats keeps the short length)
        runs, reach = (rng.uniform(0.0, 1.0, len(edges)) < far)[k], rng.uniform(12.0, 34.0, len(edges))[k]
        crease = (0.55 + 0.45 * np.exp(-(np.maximum(down, 0) / 3.0) ** 1.5)) * np.exp(-(np.maximum(down, 0) / reach) ** 2)
        fade = np.where(runs, np.maximum(fade, crease), fade)
    return ridge * high * fade, short


def main():
    folder, out = sys.argv[1:3]
    by_band_high, by_band_dark = ((0.080, 0.055), (0.40, 0.30)) if sys.argv[3:4] == ["round2"] else ((0.040, 0.028), (0.0, 0.0))
    # round 4 (the default; "round3" or "round2" as the third argument: as before): the body's hem a 2.2 cm facing with a step and a shadow line that show, a higher piping,
    # short pinched pleats where the gathers enter the yoke seam, and every third pleat running on as a shallow crease
    r4 = sys.argv[3:4] not in (["round2"], ["round3"])
    hem_cm, hem_step, hem_groove, hem_dark, cord_high = (2.2, 0.060, 0.035, 0.38, 0.115) if r4 else (HEM, 0.030, 0.022, 0.22, 0.075)
    os.makedirs(out, exist_ok=True)
    d = np.load(os.path.join(folder, NAME + "_f_med_nrw.npz"))
    n = int(d["outer"])
    uv, tris = d["T"][:n] * SIZE, d["F"]
    tris = tris[(tris < n).all(1)].astype(np.int64)
    pixel = float(d["uv_cm"]) / SIZE
    field, seen = np.zeros((SIZE, SIZE, 5)), np.zeros((SIZE, SIZE), np.uint8)
    ot.raster(uv.astype(np.float64), tris, d["lines"].astype(np.float64), field, seen)
    field = ot.spread(field, seen)
    top, bottom, side, x, code = (field[..., i] for i in range(5))
    yoke, sleeve = code > 1.5, (code > 0.5) & (code < 1.5)
    cloth = ~yoke
    inner = lambda v, at, soft: 1.0 - smooth((v - at) / soft + 0.5)          # 1 nearer than at
    groove = lambda v, at, width: np.exp(-((v - at) / width) ** 2)
    pleat, fade = gathers(x, top, far=0.34 if r4 else 0.0)
    h = np.where(cloth, 0.085 * pleat, 0.0)
    if r4:
        pinch = np.sin(x * 2 * np.pi / 0.8 + 1.5 * np.sin(x * 0.6))
        h += np.where(cloth, 0.030 * pinch * np.exp(-(top / 1.5) ** 2), 0.0)
    # a tied sleeve's band under the elbow (blouse.SLEEVES): a flat strip, a row of stitches along either edge, the sleeve gathered into it from above and the bell from below
    band = d["band"] if "band" in d.files and len(d["band"]) == 2 else None
    on_band, by_band, band_rows = np.zeros_like(h), np.zeros_like(h), lambda wide: 0.0
    if band is not None:
        mid, half = 0.5 * (band[0] + band[1]), 0.5 * (band[0] - band[1]) + BAND
        on_band = np.where(sleeve, inner(np.abs(bottom - mid), half, 0.06), 0.0)
        under, fade_under = gathers(x + 31.0, (mid - half) - bottom, 23)
        over, fade_over = gathers(x + 57.0, (bottom - (mid + half)) * 1.7, 29)
        below, above = sleeve & (bottom < mid), sleeve & (bottom >= mid)
        h += np.where(below, by_band_high[0] * under, 0.0) + np.where(above, by_band_high[1] * over, 0.0)
        h = h * (1.0 - on_band) + 0.034 * on_band - np.where(sleeve, 0.030 * (groove(bottom, mid - half - 0.04, 0.08) + groove(bottom, mid + half + 0.04, 0.08)), 0.0)
        by_band = np.where(below, by_band_dark[0] * fade_under * (1.0 - under), 0.0) + np.where(above, by_band_dark[1] * fade_over * (1.0 - over), 0.0)
        by_band = by_band * (1.0 - on_band) + np.where(sleeve, 0.30 * (groove(bottom, mid - half - 0.04, 0.12) + groove(bottom, mid + half + 0.04, 0.12)), 0.0)
        band_rows = lambda wide: np.where(sleeve, ot.stitches(bottom, x, mid - half + 0.20, 0.26, 0.12, wide) + ot.stitches(bottom, x, mid + half - 0.20, 0.26, 0.12, wide), 0.0)
    fold = np.where(sleeve, CUFF, hem_cm)
    # the hems: the turned cloth shows as a step, held by a row of small stitches that pull it in a little
    h += np.where(cloth, hem_step * inner(bottom, fold, 0.16) - hem_groove * groove(bottom, fold + 0.04, 0.09), 0.0)
    # the piping (a cord in a bias strip) between the yoke and the gathers, the binding round the neckline, both rounded
    cord = np.sqrt(np.clip(1.0 - ((bottom - 0.5 * PIPING) / (0.5 * PIPING)) ** 2, 0, 1))
    bound = np.sqrt(np.clip(1.0 - (np.clip(top - 0.55 * BINDING, 0, None) / (0.45 * BINDING)) ** 2, 0, 1)) * inner(top, BINDING, 0.05)
    h += np.where(yoke, cord_high * cord - 0.035 * groove(bottom, PIPING + 0.05, 0.08) + 0.050 * bound - 0.035 * groove(top, BINDING + 0.05, 0.08), 0.0)
    h -= 0.050 * groove(side, 0.0, 0.10)
    # (the cloth beside a row of stitches puckers)
    wave = np.sin(x * 2 * np.pi / 1.3 + 1.2 * np.sin(x * 0.8))
    h += 0.008 * wave * np.where(yoke, groove(bottom, PIPING + 0.45, 0.45) + groove(top, BINDING + 0.3, 0.45), groove(bottom, fold, 0.6))
    h += 0.007 * np.sin(np.where(yoke, bottom, top) * 2 * np.pi / 1.6) * groove(side, 0.35, 0.45)
    rows = lambda wide: np.where(yoke, ot.stitches(bottom, x, PIPING + 0.38, 0.26, 0.12, wide) + ot.stitches(top, x, BINDING - 0.16, 0.26, 0.12, wide), ot.stitches(bottom, x, fold - 0.18, 0.26, 0.12, wide)) + band_rows(wide)
    thread = np.clip(rows(0.075), 0, 1)
    h += 0.026 * thread - 0.012 * np.clip(rows(0.17), 0, 1)
    ot.save(os.path.join(out, NAME + "_normal.png"), ot.normal_of(h, pixel) * 0.5 + 0.5)
    small = lambda v: v.reshape(SIZE // 2, 2, SIZE // 2, 2).mean((1, 3))
    zero = np.zeros((SIZE // 2, SIZE // 2))
    second = np.where(yoke, np.clip(inner(bottom, PIPING, 0.07) + inner(top, BINDING, 0.07), 0, 1), np.where(sleeve, np.maximum(inner(bottom, CUFF, 0.08), on_band), 0.0))
    ot.save(os.path.join(out, NAME + "_mask.png"), np.stack([zero, small(second), zero], 2))
    dark = 0.30 * groove(side, 0.0, 0.2) + np.where(yoke, 0.40 * groove(bottom, PIPING + 0.05, 0.12) + 0.35 * groove(top, BINDING + 0.05, 0.14) + 0.25 * inner(bottom, 0.04, 0.08),
                                                    0.42 * fade * (1.0 - pleat) + 0.35 * np.exp(-(top / 0.35) ** 2) + hem_dark * groove(bottom, fold + 0.05, 0.14))
    ot.save(os.path.join(out, NAME + "_ao.png"), np.stack([small(1.0 - np.clip(dark + by_band, 0, 0.65)), small(0.84 - 0.12 * thread), zero], 2))
    ot.weave(out)
    ot.macro(out)
    print("%s: %.2f mm a texel, %.0f %% of the square used" % (NAME, 10 * pixel, 100 * seen.mean()))


if __name__ == "__main__":
    main()
