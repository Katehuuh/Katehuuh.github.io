"""The textures of the game's own garments (Docs/CYCLE7A.md, "Wardrobe"), drawn from their pattern: seams, stitches, the waistband, the edges' binding and the hem as a
normal map; where Color 2 goes; roughness and occlusion; and a twill weave that tiles, for every garment.

  python own_garments_textures.py <folder of own_garments.py --npz> <out folder>
  python own_garments_textures.py --weave <out folder>          # the weave and the blotches every garment shares, alone

Needs numpy, pillow and numba. Reads <garment>_f_med_nrw.npz (one layout for every body)."""
import os
import sys

import numpy as np
from numba import njit
from PIL import Image

SIZE = 2048
TRIM = {"FlaredSkirt": 4.2, "SwingDress": 1.2}      # the waistband's and the binding's width (cm)
HEM = {"FlaredSkirt": 2.4, "SwingDress": 2.4}


@njit(cache=True)
def raster(uv, tris, values, out, seen):
    n = out.shape[0]
    for t in range(len(tris)):
        a, b, c = uv[tris[t, 0]], uv[tris[t, 1]], uv[tris[t, 2]]
        area = (b[0] - a[0]) * (c[1] - a[1]) - (c[0] - a[0]) * (b[1] - a[1])
        if abs(area) < 1e-12:
            continue
        for y in range(max(int(min(a[1], b[1], c[1])) - 1, 0), min(int(max(a[1], b[1], c[1])) + 2, n)):
            for x in range(max(int(min(a[0], b[0], c[0])) - 1, 0), min(int(max(a[0], b[0], c[0])) + 2, n)):
                px, py = x + 0.5, y + 0.5
                u = ((b[0] - px) * (c[1] - py) - (c[0] - px) * (b[1] - py)) / area
                v = ((c[0] - px) * (a[1] - py) - (a[0] - px) * (c[1] - py)) / area
                k = 1 - u - v
                if u < -1e-6 or v < -1e-6 or k < -1e-6:
                    continue
                seen[y, x] = 1
                for ch in range(values.shape[1]):
                    out[y, x, ch] = u * values[tris[t, 0], ch] + v * values[tris[t, 1], ch] + k * values[tris[t, 2], ch]


def spread(image, seen, passes=24):
    """The panels' borders carried outward, for the smaller mips"""
    image, seen = image.copy(), seen.astype(bool).copy()
    for _ in range(passes):
        for dy, dx in ((0, 1), (0, -1), (1, 0), (-1, 0)):
            other = np.roll(seen, (dy, dx), (0, 1)) & ~seen
            image[other] = np.roll(image, (dy, dx), (0, 1))[other]
            seen |= other
    return image


def smooth(x):
    x = np.clip(x, 0, 1)
    return x * x * (3 - 2 * x)


def normal_of(h, pixel):
    """A height field (cm) as a normal map (Unreal's: green down the picture)"""
    gx = (np.roll(h, -1, 1) - np.roll(h, 1, 1)) / (2 * pixel)
    gy = (np.roll(h, -1, 0) - np.roll(h, 1, 0)) / (2 * pixel)
    n = np.stack([-gx, -gy, np.ones_like(h)], 2)
    n /= np.linalg.norm(n, axis=2, keepdims=True)
    return n


def save(path, image):
    Image.fromarray((np.clip(image, 0, 1) * 255 + 0.5).astype(np.uint8)).save(path)


def stitches(distance, along, at, length=0.32, gap=0.14, width=0.09):
    """A line of stitches at a distance from an edge: 1 on a thread"""
    on = smooth(1.0 - np.abs(((along / (length + gap)) % 1.0) * (length + gap) - length / 2) / (length / 2) * 0.9) ** 0.5
    return on * np.exp(-((distance - at) / width) ** 2)


def stitch_map(name, d, out, size=4096):
    """The threads alone (Color 2 on them, M_MwhLegacyFabric's Stitch), at 0.4 mm a pixel"""
    lines, uv, tris = d["lines"], d["T"][:len(d["lines"])] * size, d["F"]
    tris = tris[(tris < len(lines)).all(1)].astype(np.int64)
    field, seen = np.zeros((size, size, 5)), np.zeros((size, size), np.uint8)
    raster(uv.astype(np.float64), tris, lines.astype(np.float64), field, seen)
    field = spread(field, seen, 3)
    save(os.path.join(out, name + "_stitch.png"), np.repeat(threads_of(name, field, 0.055)[..., None], 3, 2))


def rows_of(name):
    """Where the rows along the hem and along the waistband or the binding lie, in cm from the edge. The thread has Color 2: beside a band of Color 2 (the dress' hem, both
    garments' upper trim) the row lies on the main cloth just past the seam, where it shows; the skirt's hem is main cloth, its row holds the fold"""
    return HEM[name] + (0.30 if name == "SwingDress" else -0.25), TRIM[name] + 0.30


def threads_of(name, field, width=0.09):
    """Where the threads of the seams lie (0 to 1): the hem, the waistband or the binding, the sides"""
    hem, edge, side, along, down = (field[..., i] for i in range(5))
    at_hem, at_trim = rows_of(name)
    thread = stitches(hem, along, at_hem, width=width) + stitches(edge, along, at_trim, width=width) + stitches(side, down, 0.30, width=width)
    if name == "FlaredSkirt":
        thread = thread + stitches(edge, along, 0.35, width=width)
    return np.clip(thread, 0, 1)


def garment(name, folder, out):
    d = np.load(os.path.join(folder, "%s_f_med_nrw.npz" % name))
    lines, uv, tris = d["lines"], d["T"][:len(d["lines"])] * SIZE, d["F"]
    tris = tris[(tris < len(lines)).all(1)].astype(np.int64)
    pixel = float(d["uv_cm"]) / SIZE
    field, seen = np.zeros((SIZE, SIZE, 5)), np.zeros((SIZE, SIZE), np.uint8)
    raster(uv.astype(np.float64), tris, lines.astype(np.float64), field, seen)
    field = spread(field, seen)
    hem, edge, side, along, down = (field[..., i] for i in range(5))
    trim, fold = TRIM[name], HEM[name]
    step = lambda x, at, soft: 1.0 - smooth((x - at) / soft + 0.5)
    h = 0.045 * step(edge, trim, 0.14) + 0.035 * step(hem, fold, 0.16)
    # (the seams sink in: under the waistband or the binding, over the hem, at the sides; the cloth beside a line of stitches puckers a little)
    h -= 0.05 * np.exp(-((edge - trim - 0.06) / 0.07) ** 2) + 0.03 * np.exp(-((hem - fold - 0.05) / 0.07) ** 2)
    h -= 0.06 * np.exp(-(side / 0.09) ** 2)
    pucker = np.sin(along * 2 * np.pi / 1.7 + 1.3 * np.sin(along * 0.9))
    h += 0.010 * pucker * (np.exp(-((hem - fold) / 0.7) ** 2) + np.exp(-((edge - trim - 0.5) / 0.7) ** 2))
    thread = threads_of(name, field)
    h += 0.030 * thread - 0.012 * np.clip(stitches(hem, along, rows_of(name)[0], width=0.2) + stitches(edge, along, rows_of(name)[1], width=0.2), 0, 1)
    save(os.path.join(out, name + "_normal.png"), normal_of(h, pixel) * 0.5 + 0.5)
    second = np.clip(step(edge, trim, 0.10) + (step(hem, fold, 0.10) if name == "SwingDress" else 0.0), 0, 1)
    small = lambda x: x.reshape(SIZE // 2, 2, SIZE // 2, 2).mean((1, 3))
    zero = np.zeros((SIZE // 2, SIZE // 2))
    # (the mask at full size: at half of it the edge of a band is 1.6 mm wide steps)
    save(os.path.join(out, name + "_mask.png"), np.stack([np.zeros_like(second), second, np.zeros_like(second)], 2))
    stitch_map(name, d, out)
    grooves = 0.35 * np.exp(-(side / 0.2) ** 2) + 0.35 * np.exp(-((edge - trim - 0.05) / 0.2) ** 2) + 0.25 * np.exp(-((hem - fold - 0.05) / 0.2) ** 2)
    save(os.path.join(out, name + "_ao.png"), np.stack([small(1.0 - np.clip(grooves, 0, 0.6)), small(0.86 - 0.12 * thread), zero], 2))


def weave(out, size=512, threads=16):
    """A 2/2 twill that tiles, close enough to look at: every thread twisted from its fibres, a little thicker here and thinner there, no two alike in tone"""
    y, x = np.meshgrid(np.arange(size) + 0.5, np.arange(size) + 0.5, indexing="ij")
    rng = np.random.default_rng(3)
    # (the tile is only 16 threads wide, as the garments' DetailTiling and the trim sheets of patterns/ count on, and comes back every 1.5 cm: a thread that stands out would draw a grid)
    each = lambda: np.clip(rng.standard_normal(threads), -1, 1)
    # (slow waves that tile: a thread runs a little off its line)
    waves = lambda along, seed: sum(np.sin(2 * np.pi * (k * along / size + p)) * q / k for k, p, q in zip(
        (1, 2, 3, 5), np.random.default_rng(seed).random(4), np.random.default_rng(seed + 1).standard_normal(4)))
    u, v = x / size * threads + 0.05 * waves(y, 11), y / size * threads + 0.05 * waves(x, 21)
    iu, iv = np.floor(u).astype(int) % threads, np.floor(v).astype(int) % threads
    fu, fv = 2 * (u - np.floor(u) - 0.5), 2 * (v - np.floor(v) - 0.5)
    warp_up = (iu + iv) % 4 < 2
    # (how far along its float a thread is: it dives at both ends of the two threads it covers)
    float_warp, float_weft = ((iu + iv) % 4) + (fv + 1) / 2, ((iu + iv) % 4) - 2 + (fu + 1) / 2
    thick_warp = 1.0 + 0.03 * each()[iu] + 0.05 * np.sin(2 * np.pi * (3 * y / size + rng.random(threads)[iu]))
    thick_weft = 1.0 + 0.03 * each()[iv] + 0.05 * np.sin(2 * np.pi * (3 * x / size + rng.random(threads)[iv]))
    # (the twist: fibres at a slant across the thread, 6 to a crossing)
    fibre = lambda across, along: 0.5 + 0.5 * np.sin(2 * np.pi * (1.5 * along + 1.2 * across))
    warp = np.sqrt(np.clip(1 - (fu / thick_warp) ** 2, 0, 1)) * (0.45 + 0.55 * np.sin(np.pi * np.clip(float_warp / 2, 0, 1)) ** 0.7) + 0.10 * fibre(fu, y / size * threads)
    weft = np.sqrt(np.clip(1 - (fv / thick_weft) ** 2, 0, 1)) * (0.45 + 0.55 * np.sin(np.pi * np.clip(float_weft / 2, 0, 1)) ** 0.7) + 0.10 * fibre(fv, x / size * threads)
    h = np.where(warp_up, warp, 0.92 * weft)
    pixels = size / threads
    save(os.path.join(out, "weave_normal.png"), normal_of(h * 0.22 * pixels, 1.0) * 0.5 + 0.5)
    tone = np.where(warp_up, 0.012 * each()[iu], 0.012 * each()[iv])
    grain = np.fft.fft2(rng.standard_normal((size, size)))
    k = np.hypot(np.fft.fftfreq(size)[:, None], np.fft.fftfreq(size)[None]) * size
    grain = np.real(np.fft.ifft2(grain * np.exp(-(k / 160.0) ** 2)))
    tone = 0.5 + 0.42 * (h - h.mean()) + tone + 0.03 * grain / grain.std()
    # (red the tone, green the colour against its own average, blue the tone again: the layout of the legacy garments' variation, MwhLegacyFabric.cpp)
    save(os.path.join(out, "weave_variation.png"), np.stack([tone, np.full_like(tone, 0.5), tone], 2))


def macro(out, size=256):
    """Soft blotches that tile: the cloth's uneven tone"""
    rng = np.random.default_rng(5)
    f = np.fft.fft2(rng.standard_normal((size, size)))
    k = np.hypot(np.fft.fftfreq(size)[:, None], np.fft.fftfreq(size)[None]) * size
    n = np.real(np.fft.ifft2(f * np.exp(-(k / 9.0) ** 2)))
    n = 0.5 + 0.18 * n / n.std()
    save(os.path.join(out, "macro_variation.png"), np.stack([n] * 3, 2))


def main():
    if sys.argv[1] == "--weave":
        # (the weave and the blotches alone, into a folder that holds the garments' own maps)
        os.makedirs(sys.argv[2], exist_ok=True)
        weave(sys.argv[2])
        return macro(sys.argv[2])
    if os.environ.get("MWH_OWN_CUT") != "c7a":
        # (the skirt's and the dress's cuts since cycle 8 have a trim sheet: patterns/refine_textures.py draws it, with this module's weave)
        sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "patterns"))
        import refine_textures
        return refine_textures.main()
    folder, out = sys.argv[1:3]
    os.makedirs(out, exist_ok=True)
    for name in TRIM:
        garment(name, folder, out)
    weave(out)
    macro(out)


if __name__ == "__main__":
    main()
