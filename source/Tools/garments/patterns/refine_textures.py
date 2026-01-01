"""The textures of the skirt and the dress as patterns/refine.py cuts them: a trim sheet (seams, binding, hem, facing, waistband, button and zip pull, with the
weave drawn in at its true size) in the first rows, the panels below it (soft, with a pucker along the seams; their weave is the material's detail map).

  python patterns/refine_textures.py <folder of own_garments.py --npz> <out folder> [FlaredSkirt SwingDress]

Writes <garment>_{normal,mask,ao}.png as own_garments_textures.py does for the first cuts, and that module's weave and blotches. MWH_OWN_CUT=c7a: the first cuts'."""
import os
import sys

import numpy as np
from PIL import Image
from scipy import ndimage

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [HERE, os.path.join(HERE, "..")]
import own_garments_textures as first          # noqa: E402  (raster, spread, normal_of, weave, macro)
import refine                                  # noqa: E402  (STRIPS, SEAM, TAPE, HEM: the layout the meshes use)

SIZE = refine.SHEET
DU = refine.TILE / SIZE                        # cm to a pixel along a strip
THREAD = 0.0906                                # cm from thread to thread (the panels': their width / DetailTiling / 16)


def smooth(x):
    x = np.clip(x, 0, 1)
    return x * x * (3 - 2 * x)


def bump(x, width):
    return np.exp(-(x / width) ** 2)


def twill(x, y, turn=0.0):
    """The weave's height (0..1) at a place in cm. Along the strip a whole number of threads goes into a tile"""
    k = round(refine.TILE / THREAD / 4) * 4 / refine.TILE
    if turn:
        # (on the bias, as a binding is cut: both threads at 45 degrees; the count along the strip stays whole)
        k = round(refine.TILE * k * np.sqrt(0.5) / 4) * 4 / refine.TILE
        u, v = (x + y) * k, (y - x) * k
    else:
        u, v = x * k, y * k
    iu, iv = np.floor(u).astype(int), np.floor(v).astype(int)
    fu, fv = 2 * (u - iu - 0.5), 2 * (v - iv - 0.5)
    up = (iu + iv) % 4 < 2
    warp = np.sqrt(np.clip(1 - fu ** 2, 0, 1)) * (1 - 0.5 * fv ** 2)
    weft = np.sqrt(np.clip(1 - fv ** 2, 0, 1)) * (1 - 0.5 * fu ** 2)
    return np.where(up, 0.55 + 0.45 * warp, 0.45 * weft + 0.10)


def stitch(x, off, period=0.40, length=0.29, width=0.040):
    """A row of stitches: 1 on the thread, and how deep the cloth is drawn in round it. A whole number goes into a tile"""
    period = refine.TILE / round(refine.TILE / period)
    s = (x % period) - period / 2
    along = smooth((length / 2 - np.abs(s)) / 0.05 + 0.5)
    lie = off + 0.10 * width * np.sin(np.pi * s / length)
    return along * smooth((width - np.abs(lie)) / (0.6 * width) + 0.2), bump(off, 2.6 * width) * (0.55 + 0.45 * np.cos(2 * np.pi * s / period))


def wander(x, waves, seed):
    """An uneven line that closes along a tile: -1..1"""
    rng = np.random.default_rng(seed)
    out = sum(rng.uniform(0.5, 1.0) * np.sin(2 * np.pi * n * x / refine.TILE + rng.uniform(0, 6.28)) for n in waves)
    return out / len(waves)


def strip(name):
    """A strip's pixels: its rows, and the place of each pixel in cm (along, across). A few rows more on both sides, for the smaller mips"""
    at, cm, px = refine.STRIPS[name]
    rows = np.arange(at - refine.GUTTER // 2, at + int(round(cm * px)) + refine.GUTTER // 2)
    y = (rows + 0.5 - at) / px
    x = (np.arange(SIZE) + 0.5) * DU
    X, Y = np.meshgrid(x, y)
    return rows, X, Y, 1.0 / px


class Sheet:
    def __init__(self, contrast_hem):
        self.normal = np.zeros((refine.ROWS, SIZE, 3))
        self.normal[..., 2] = 1.0
        self.second = np.zeros((refine.ROWS, SIZE))
        self.dark = np.zeros((refine.ROWS, SIZE))            # occlusion, 0 none
        self.rough = np.full((refine.ROWS, SIZE), 0.86)
        for name in ("seam", "tape", "hem", "facing", "band", "parts"):
            rows, x, y, dy = strip(name)
            h, second, dark, rough = getattr(self, name)(x, y, contrast_hem)
            gx = (np.roll(h, -1, 1) - np.roll(h, 1, 1)) / (2 * DU)
            gy = np.gradient(h, dy, axis=0)
            n = np.stack([-gx, -gy, np.ones_like(h)], 2)
            keep = (rows >= 0) & (rows < refine.ROWS)
            rows = rows[keep]
            self.normal[rows] = (n / np.linalg.norm(n, axis=2, keepdims=True))[keep]
            self.second[rows], self.dark[rows], self.rough[rows] = second[keep], dark[keep], rough[keep]

    WEAVE = 0.0055

    def seam(self, x, y, _):
        """Two pieces joined and pressed open: a sharp groove, the allowances' faint ridges beside it, an edge stitch on one side"""
        off = y - refine.SEAM
        groove = bump(off, 0.045)
        h = self.WEAVE * twill(x, y) * (1 - groove)
        # (deep enough to be read at arm's length: at 0.026 over 0.055 cm the panels' joints were hairlines)
        h += 0.050 * (1 - np.exp(-np.abs(off) / 0.085)) - 0.050
        ends = 1 - smooth((np.abs(off) - 0.30) / 0.28)
        h += 0.018 * ends * wander(x, (9, 13, 17, 22, 29), 4) * bump(off - 0.05, 0.30)
        thread, drawn = stitch(x, off - 0.20)
        h += 0.026 * thread - 0.016 * drawn
        return h, 0.7 * thread, np.clip(0.75 * bump(off, 0.050) + 0.20 * bump(off, 0.20) + 0.34 * drawn * (1 - thread), 0, 0.85), 0.86 - 0.14 * thread

    def tape(self, x, y, _):
        """A binding cut on the bias, folded over the edge and stitched near its inner fold"""
        h = self.WEAVE * twill(x, y, 0.785)
        outside = 1 - smooth((y - 0.60) / 0.15)
        thread, drawn = stitch(x, y - 0.115, 0.34, 0.25)
        inside, drawn2 = stitch(x + 0.1, y - 1.50, 0.34, 0.20)
        h += 0.024 * thread - 0.018 * drawn + 0.02 * inside
        # (the bias is eased round the curve: faint slanting ripples between the stitches and the fold)
        h += 0.0035 * np.sin(2 * np.pi * (41 * x / refine.TILE + 0.8 * y)) * bump(y - 0.30, 0.22) * outside
        dark = 0.55 * (1 - smooth(y / 0.05)) + 0.30 * drawn * (1 - thread) + 0.25 * smooth((y - 0.85) / 0.2)
        return h, 1.0 - thread, np.clip(dark, 0, 0.8), 0.84 - 0.12 * thread

    def hem(self, x, y, contrast):
        """The hem's outside from its inner edge down, the fold, the inside. The dress's is a band of the second colour, the skirt's its own cloth turned up twice"""
        outside = 1 - smooth((y - refine.HEM - 0.1) / 0.1)
        h = self.WEAVE * twill(x, y)
        at = 0.10
        thread, drawn = stitch(x, y - (at + 0.13 if contrast else 0.16))
        low, drawn_low = stitch(x + 0.13, y - 1.66)
        h += 0.020 * smooth((y - at) / 0.05) * outside + 0.007 * wander(x, (7, 11, 16, 23), 8) * bump(y - 0.5, 0.55) * outside
        h += 0.026 * thread - 0.018 * drawn
        dark = 0.45 * bump(y - at, 0.05) * (1.0 if contrast else 0.45) + 0.30 * drawn * (1 - thread)
        if contrast:
            h += 0.024 * low - 0.016 * drawn_low
            dark = dark + 0.25 * drawn_low * (1 - low)
            second = smooth((y - at) / 0.02 + 0.5) * (1 - thread) * (1 - low)
        else:
            low = 0.0 * low
            second = thread
        inner, drawn_in = stitch(x + 0.07, y - 3.45, 0.40, 0.16)
        return h + 0.02 * inner, second, np.clip(dark + 0.35 * smooth((y - refine.HEM - 0.25) / 0.2), 0, 0.8), 0.86 - 0.13 * np.clip(thread + low, 0, 1)

    def facing(self, x, y, _):
        """The inside: a smooth lining cloth, its loose edge overlocked"""
        h = 0.4 * self.WEAVE * twill(x, y)
        edge = smooth((y - 2.95) / 0.06)
        tooth = np.abs(((x / 0.25) % 1.0) - 0.5) * 2
        loop = bump(y - 3.0 - 0.32 * tooth, 0.05)
        h += 0.02 * loop * edge
        under, drawn = stitch(x, y - 0.35, 0.40, 0.28)
        h += 0.02 * under - 0.012 * drawn
        return h, np.ones_like(x), np.clip(0.35 + 0.15 * edge * (1 - loop), 0, 0.8), 0.70 + 0.1 * edge

    def band(self, x, y, _):
        """The waistband from inside over its top fold down to the skirt: stiff, two rows of topstitching, its lower edge in a ditch"""
        h = self.WEAVE * twill(x, y)
        a, da = stitch(x, y - 0.62)
        b, db = stitch(x + 0.2, y - 3.62)
        thread, drawn = np.clip(a + b, 0, 1), np.clip(da + db, 0, 1)
        h += 0.028 * thread - 0.020 * drawn + 0.004 * wander(x, (5, 8, 11), 12) * bump(y - 2.1, 0.9)
        dark = 0.30 * drawn * (1 - thread) + 0.6 * smooth((y - 3.86) / 0.07) + 0.3 * (1 - smooth((y - 0.05) / 0.2))
        return h, 1.0 - thread, np.clip(dark, 0, 0.8), 0.84 - 0.12 * thread

    def parts(self, x, y, _):
        """The button (four holes, its thread through them) and the zip's pull: smooth, a little shine"""
        cu, cv = refine.PARTS["button"]
        dx, dy = x - cu, y - cv
        r = np.hypot(dx, dy)
        h = np.zeros_like(x)
        dark = 0.45 * bump(r - 0.62, 0.05) * (r < 1.02)
        for sx, sy in ((-1, -1), (-1, 1), (1, -1), (1, 1)):
            hole = 1 - smooth((np.hypot(dx - 0.17 * sx, dy - 0.17 * sy) - 0.075) / 0.03 + 0.5)
            h -= 0.05 * hole
            dark = np.maximum(dark, 0.85 * hole)
        second = np.ones_like(x)
        for s in (-1, 1):
            thread = (np.abs(dx) < 0.17) * (1 - smooth((np.abs(dy - 0.17 * s) - 0.045) / 0.02 + 0.5))
            h += 0.03 * thread
            second = np.minimum(second, 1 - thread)
            dark = np.where(thread > 0.5, 0.1, dark)
        return h, second, np.clip(dark, 0, 0.9), np.full_like(x, 0.42)


def soft_noise(size, stretch, seed):
    """Smooth unevenness, longer down than across (pixels), -1..1 or so"""
    rng = np.random.default_rng(seed)
    f = np.fft.fft2(rng.standard_normal((size, size)))
    ky, kx = np.meshgrid(np.fft.fftfreq(size), np.fft.fftfreq(size), indexing="ij")
    n = np.real(np.fft.ifft2(f * np.exp(-2 * (np.pi ** 2) * ((kx * stretch[0]) ** 2 + (ky * stretch[1]) ** 2))))
    return n / (2.2 * n.std())


def crease(along, down, way, period, wander_cm, pixel, seed):
    """The height (-1..1) of a run of soft folds side by side in the plane of the cloth (cm: along, down), their crests at the angle way (degrees from level) and period apart, bent and of
    unequal width as cloth has them: rounded crests, narrower valleys"""
    a = np.radians(way)
    bent = wander_cm * soft_noise(SIZE, (5.0 / pixel, 5.0 / pixel), seed)
    phase = 2 * np.pi * (np.sin(a) * along + np.cos(a) * down + bent) / period
    wave = 0.5 + 0.5 * np.sin(phase)
    return 2.0 * np.sqrt(wave + 1e-4) - 1.0


def bodice(hem, down, along, seen, front, waist, pixel):
    """What a cut and sewn bodice shows when it is worn, as height (cm): the cloth gathers a little over the waist seam, more to the sides and in the small of the back; short pulls run
    from the armholes to the fullest place in front, and to the shoulder blades behind; a slack fold hangs under each. A knit skin has none of that"""
    up = waist - down                                         # (cm over the waist's seam)
    half = np.abs(along)
    gate = lambda x, a, b: smooth((x - a) / (b - a))
    patchy = lambda seed, across, tall: 0.55 + 0.45 * np.clip(1.6 * soft_noise(SIZE, (across / pixel, tall / pixel), seed), -1, 1)
    # the waist: three or four level folds, the lowest the strongest, broken along their length
    level = crease(along, down, 3.0, 2.3, 0.85, pixel, 31)
    lying = np.exp(-np.maximum(up - 0.6, 0) / 3.2) * gate(up, 0.3, 1.2) * (np.where(front, 0.55, 0.9) + 0.45 * gate(half, 5.0, 13.0))
    h = 0.085 * level * lying * patchy(32, 4.5, 1.2)
    # the side: slanting from the waist's side up to the fullest place
    slant = crease(half, down, -38.0, 3.1, 0.9, pixel, 33)
    h += 0.070 * slant * gate(half, 6.0, 12.0) * gate(up, 3.0, 6.0) * (1 - gate(up, 10.0, 15.0)) * patchy(34, 2.4, 2.4)
    # the armhole: pulls that run out from its lowest place, inward and down
    arm_down = waist - 17.3
    x, y = half - 16.5, down - arm_down
    r, way = np.hypot(x, y), np.arctan2(y, -x)
    fan = np.sqrt(0.5 + 0.5 * np.sin(way * 13.0 + 1.1 * soft_noise(SIZE, (3.0 / pixel, 3.0 / pixel), 35)) + 1e-4) * 2.0 - 1.0
    h += 0.075 * fan * gate(r, 1.2, 3.0) * (1 - gate(r, 5.5, 10.0)) * gate(way, -0.5, 0.1) * (1 - gate(way, 1.2, 1.7)) * patchy(36, 2.0, 2.0)
    return h * seen * (up > 0)


def garment(name, folder, out):
    d = np.load(os.path.join(folder, "%s_f_med_nrw.npz" % name))
    lines, uv, tris = d["lines"], d["T"] * SIZE, d["F"].astype(np.int64)
    flat = ~np.isnan(lines[:, 0])
    tris = tris[flat[tris].all(1)]
    pixel = float(d["uv_cm"]) / SIZE
    field, seen = np.zeros((SIZE, SIZE, 4)), np.zeros((SIZE, SIZE), np.uint8)
    first.raster(uv.astype(np.float64), tris, np.nan_to_num(lines).astype(np.float64), field, seen)
    # ---- the panels: soft long unevenness (cloth is never as smooth as a sheet of plastic) and the pucker the seams' stitches leave
    if name == "SwingDress":
        # (each panel's places go on past its edge: a fold that ended there drew a bright line beside the seam)
        there = ndimage.distance_transform_edt(seen == 0, return_distances=False, return_indices=True)
        field, seen = field[tuple(there)], np.ones_like(seen)
    hem, down, seam, along = (field[..., i] for i in range(4))
    h = 0.050 * soft_noise(SIZE, (1.5 / pixel, 7.0 / pixel), 21) + 0.012 * soft_noise(SIZE, (0.5 / pixel, 1.6 / pixel), 22)
    near = np.exp(-np.maximum(seam - refine.SEAM, 0) / 0.8) * seen
    h += 0.016 * near * soft_noise(SIZE, (0.9 / pixel, 0.42 / pixel), 23)
    edge = np.exp(-np.maximum(hem - refine.HEM, 0) / 0.9) * seen
    h += 0.016 * edge * soft_noise(SIZE, (0.42 / pixel, 0.9 / pixel), 24)
    if name == "SwingDress":
        # (the waist's place down the pattern: from the design itself, where its lower panels begin)
        front = np.arange(SIZE)[None, :] < SIZE // 2
        waist = float(d["waist_cm"])
        h += bodice(hem, down, along, seen, front, waist, pixel)
        away = np.minimum(np.maximum(seam - refine.SEAM, 0), np.maximum(np.abs(down - waist) - refine.WAIST_SEAM, 0))
        h += 0.022 * np.exp(-away / 0.7) * seen * soft_noise(SIZE, (0.55 / pixel, 0.55 / pixel), 25)
    normal = first.normal_of(h, pixel)
    sheet = Sheet(contrast_hem=name == "SwingDress")
    normal[:refine.ROWS] = sheet.normal
    if name == "SwingDress":
        # (all of it a third stronger: on a light cloth the relief of a plain weave is hardly seen)
        normal[..., :2] *= 1.3
        normal /= np.linalg.norm(normal, axis=2, keepdims=True)
    first.save(os.path.join(out, name + "_normal.png"), normal * 0.5 + 0.5)
    small = lambda x: x.reshape(SIZE // 2, 2, SIZE // 2, 2).mean((1, 3))
    zero = np.zeros((SIZE // 2, SIZE // 2))
    second = np.zeros((SIZE, SIZE))
    second[:refine.ROWS] = sheet.second
    first.save(os.path.join(out, name + "_mask.png"), np.stack([zero, small(second), zero], 2))
    occlusion, rough = np.ones((SIZE, SIZE)), np.full((SIZE, SIZE), 0.86)
    occlusion[:refine.ROWS], rough[:refine.ROWS] = 1.0 - sheet.dark, sheet.rough
    first.save(os.path.join(out, name + "_ao.png"), np.stack([small(occlusion), small(rough), zero], 2))
    print(name, "a panel's pixel %.2f mm, DetailTiling for threads of %.2f mm: %.0f" % (10 * pixel, 10 * THREAD, float(d["uv_cm"]) / THREAD / 16), "trim rows", refine.ROWS)


def main():
    folder, out = sys.argv[1:3]
    os.makedirs(out, exist_ok=True)
    if os.environ.get("MWH_OWN_CUT") == "c7a":
        return first.main()
    for name in sys.argv[3:] or ("FlaredSkirt", "SwingDress"):
        garment(name, folder, out)
    first.weave(out)
    first.macro(out)


if __name__ == "__main__":
    main()
