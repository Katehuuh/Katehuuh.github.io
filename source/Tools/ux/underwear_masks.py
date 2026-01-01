"""Underwear styles as skin-mask variants (Docs/UX_ROUND.md, D).

The Creator draws the underwear from one 2048x2048 RGBA mask (Underwear_Mask) that the body material samples in the body's UV space
(u - 1: the body's UVs are in the second U tile) and the face material in the head's UV space. The two UV layouts share most texels
of the texture. Measured on the template meshes (the head: its skin section only, the first of the face mesh's sections; the teeth,
eyes and lashes use the same UV square for their own textures):
  - the body prints R (the top, waist up to the shoulders), G (the bottom, the briefs) and B (the trims: the briefs' waistband, which
    prints by itself above the briefs);
  - the face material prints only B, as the top on the head's neck and upper chest (the straps over the shoulders and the back's
    yoke), switched by its Show Top Underwear. Those head texels are the body's waistband texels: in the Creator's own set the two
    coincide by design.
So a style that has a top other than the Creator's cannot share one mask between the two materials (its straps on the head would
print a band round the body's waist): each such style gets a head mask of its own (B only), which the face material takes.

The print's colour (UX round 3): every style has one on the body, and a style with a top one on the head too (the face material's
Underwear_Chest_BaseColor), so a hem or a strap runs on across the seam between the two materials with no cut, step or colour change.
The Creator's sports set and briefs take their layout from the Creator's own base colours (its body and chest underwear maps): where
those are dark (its waistband, leg and side-panel seams, the top's neckline, armholes and straps) the print is the hem grey, elsewhere
the print grey, the weave and seams filtered out and the edge a smooth ramp. The other styles are garment shapes drawn on the body:
the bra's under-band, shaped cups, gore and straps from the cups' outer top to the middle of the shoulder; the bikini's string and
two separate triangles; their bands, strings and straps in the hem grey, the cups' and triangles' edges with a narrow trim.

Each texel of each mesh is given its position on the neutral body (the mesh rasterised in its own UV space) and a style says, in
centimetres, which positions are covered; the print follows the body's surface at any shape, because it lives in the texture.
Texels outside every UV island (the gutter) are filled from the islands (push-pull), so sampling at an island's edge, and the lower
mips, never pull in an empty texel (a dashed line along a UV seam otherwise). The styles with the Creator's hems (its sports set and
briefs) also get a body print colour: the print's grey, its hems (the edges of the top and the bottom, and the waistband) darker, as
the Creator's base colour has them.

    python underwear_masks.py --base-mask <the Creator's 2k underwear mask png> --mesh <prefix of mwh.meshdump files, e.g. Saved/MwhP2/template>
                              --body-color <the Creator's 2k body underwear base colour png> --chest-color <its chest underwear base colour png>
                              --out <folder> [--preview]

Writes <out>/mask_<style>.png (the body's, and the face's for the Creator's set and the styles without a top), head_<style>.png (the
face's, a style with its own top), color_<style>.png (1024, the body print's colour), headcolor_<style>.png (1024, the head's, a style
with a top), all RGBA with A = 255, and with --preview <out>/preview_<style>.png (the body and the head's neck from the front, the back
and the side, coloured by the masks) and <out>/colorpreview_<style>.png (the same, in the print's colours).
Needs numpy and Pillow (Tools/local_paths.json: MWH_LOOK_PYTHON).
"""
import argparse
import json
import os
import sys

import numpy as np
from PIL import Image

SIZE = 2048
AA = 0.08          # cm: half the width of an edge's soft ramp (2048 px over the body's UV islands is about 18 px per cm)
YC = 2.5           # cm: the torso's front-to-back middle (its depth runs -12 .. 17)
HEAD_TOP_Z = 150.0 # cm: the straps end here on the head (the trapezius at the straps is at about 146; the jaw starts above 154)
ARM_X = 19.5       # cm: a top's band stops here (the torso is about 15.5 cm half-wide at the band, the arms hang from about 21 cm)
PRINT_GREY = 128   # the print's colour (sRGB), the mean of the Creator's underwear base colour
HEM_GREY = 92      # its hems: half the main colour's reflectance, as measured on the Creator's base colour (waistband 82 against 112 rendered)
HEM_CM = 1.0       # a hem's width on the body (the Creator's leg and neck hems)
TRIM_CM = 0.5      # the narrow trim along a drawn cup's or triangle's edge
# The Creator's base colours: the print grey is about 128 (sRGB) and its hems about 106; between them, the ramp that makes a texel a hem
# (after the weave is filtered out)
CREATOR_HEM_HI = 118.5
CREATOR_HEM_LO = 114.5
# A printed edge is clean: the Creator's mask and hems (drawn for a knitted cloth, whose folds hide their frayed texel edges) are
# smoothed over this many texels (2048 over the body: about 18 texels a centimetre) and given back a sharp, even edge
EDGE_SMOOTH_TEXELS = 3.0
# The template body (cm, the feet at 0, the front +y): the breasts' fold under them at about z 119.6, their points at x 7.5 and z 125,
# their top at about 131; the shoulders' top at about z 143 a hand's width out from the neck (x 15)
UNDERBUST_Z = 119.6
SHOULDER_X = 15.0
SHOULDER_Z = 143.0


# ------------------------------------------------------------------------------------------------ rasterising a mesh into its UV space
def rasterise(pos, uv, idx, u_offset):
    """Per texel of the UV space: the mesh's position there (nan where no triangle covers it)."""
    out = np.full((SIZE, SIZE, 3), np.nan, dtype=np.float32)
    tri_uv = uv[idx].copy()
    tri_uv[:, :, 0] -= u_offset
    px = tri_uv[:, :, 0] * SIZE
    py = tri_uv[:, :, 1] * SIZE
    for t in range(len(idx)):
        x = px[t]
        y = py[t]
        x0, x1 = int(np.floor(x.min())), int(np.ceil(x.max()))
        y0, y1 = int(np.floor(y.min())), int(np.ceil(y.max()))
        if x1 < 0 or y1 < 0 or x0 >= SIZE or y0 >= SIZE:
            continue
        x0, y0 = max(x0, 0), max(y0, 0)
        x1, y1 = min(x1, SIZE - 1), min(y1, SIZE - 1)
        gx, gy = np.meshgrid(np.arange(x0, x1 + 1) + 0.5, np.arange(y0, y1 + 1) + 0.5)
        d = (y[1] - y[2]) * (x[0] - x[2]) + (x[2] - x[1]) * (y[0] - y[2])
        if abs(d) < 1e-9:
            continue
        a = ((y[1] - y[2]) * (gx - x[2]) + (x[2] - x[1]) * (gy - y[2])) / d
        b = ((y[2] - y[0]) * (gx - x[2]) + (x[0] - x[2]) * (gy - y[2])) / d
        c = 1 - a - b
        inside = (a >= -0.02) & (b >= -0.02) & (c >= -0.02)
        if not inside.any():
            continue
        p = pos[idx[t]]
        val = a[..., None] * p[0] + b[..., None] * p[1] + c[..., None] * p[2]
        sub = out[y0:y1 + 1, x0:x1 + 1]
        sub[inside] = val[inside]
    return out


def skin_triangles(prefix, part, idx):
    """The mesh's skin triangles: the first section's (the face mesh's other sections are the teeth, eyes, lashes...)."""
    meta_path = "%s_%s_meta.json" % (prefix, part)
    if not os.path.exists(meta_path):
        return idx
    sections = json.load(open(meta_path)).get("sections") or []
    if not sections:
        return idx
    first = min(sections, key=lambda s: s["base_index"])
    start = first["base_index"] // 3
    return idx[start:start + first["triangles"]]


# ------------------------------------------------------------------------------------------------ filling the gutter
def push_pull(img, valid):
    """Every invalid texel takes the islands' values from around it: a few rings of the nearest valid neighbours' mean, then a
    pyramid average for the rest (the mips then never mix an island with an empty gutter)."""
    img = img.astype(np.float32).copy()
    v = valid.copy()
    # (rings first: the texels next to an island take its own edge values)
    for _ in range(4):
        acc = np.zeros_like(img)
        cnt = np.zeros(v.shape, np.float32)
        for dy in (-1, 0, 1):
            for dx in (-1, 0, 1):
                if dx == 0 and dy == 0:
                    continue
                sv = np.roll(np.roll(v, dy, 0), dx, 1)
                si = np.roll(np.roll(img, dy, 0), dx, 1)
                acc += si * sv[..., None]
                cnt += sv
        grow = ~v & (cnt > 0)
        img[grow] = acc[grow] / cnt[grow][:, None]
        v = v | grow
    # the pyramid: down with weights, up filling the holes
    levels = [(img * v[..., None], v.astype(np.float32))]
    while levels[-1][1].shape[0] > 1:
        i, w = levels[-1]
        h, wd = w.shape
        i2 = i.reshape(h // 2, 2, wd // 2, 2, -1).sum(axis=(1, 3))
        w2 = w.reshape(h // 2, 2, wd // 2, 2).sum(axis=(1, 3))
        levels.append((i2, w2))
    filled = levels[-1][0] / np.maximum(levels[-1][1], 1e-6)[..., None]
    for i, w in reversed(levels[:-1]):
        up = np.repeat(np.repeat(filled, 2, axis=0), 2, axis=1)
        mean = i / np.maximum(w, 1e-6)[..., None]
        filled = np.where((w > 0)[..., None], mean, up)
    return np.where(v[..., None], img, filled)


# ------------------------------------------------------------------------------------------------ shapes (distances in cm, positive inside)
def ramp(d):
    return np.clip(0.5 + d / (2 * AA), 0.0, 1.0)


def polygon_sd(px, pz, poly):
    """Signed distance (positive inside) to a convex-or-not polygon in the (x, z) plane, vectorised."""
    poly = np.asarray(poly, dtype=np.float64)
    n = len(poly)
    best = np.full(px.shape, np.inf)
    inside = np.zeros(px.shape, dtype=bool)
    for i in range(n):
        a, b = poly[i], poly[(i + 1) % n]
        ab = b - a
        t = np.clip(((px - a[0]) * ab[0] + (pz - a[1]) * ab[1]) / (ab @ ab), 0, 1)
        dx = px - (a[0] + t * ab[0])
        dz = pz - (a[1] + t * ab[1])
        best = np.minimum(best, np.hypot(dx, dz))
        # even-odd rule
        cond = ((a[1] > pz) != (b[1] > pz)) & (px < (b[0] - a[0]) * (pz - a[1]) / (b[1] - a[1] + 1e-12) + a[0])
        inside ^= cond
    return np.where(inside, best, -best)


def front_weight(x, y):
    """1 at the front centre, 0 at the back centre, by the angle round the torso (a rise from the back to the front spreads over the
    hip's whole side instead of a few centimetres of depth, which kinked the strings)."""
    theta = np.arctan2(np.abs(x), y - YC)
    return 0.5 * (1.0 + np.cos(theta))


def catmull_rom(points, samples=12):
    """A smooth closed curve through the points (Catmull-Rom), as a dense polygon."""
    pts = np.asarray(points, dtype=np.float64)
    n = len(pts)
    out = []
    for i in range(n):
        p0, p1, p2, p3 = pts[(i - 1) % n], pts[i], pts[(i + 1) % n], pts[(i + 2) % n]
        for k in range(samples):
            t = k / samples
            t2, t3 = t * t, t * t * t
            out.append(0.5 * ((2 * p1) + (-p0 + p2) * t + (2 * p0 - 5 * p1 + 4 * p2 - p3) * t2 + (-p0 + 3 * p1 - 3 * p2 + p3) * t3))
    return np.array(out)


def strap_sd(x, y, z, front_from, back_to, half_width):
    """A strap over the shoulder: on the front from front_from (x, z) up and out to the shoulder's top (SHOULDER_X, SHOULDER_Z), over it,
    and down the back to back_to (x, z); its distance (positive inside) across, by the strap's x at each height."""
    ax = np.abs(x)
    fx, fz = front_from
    bx, bz = back_to
    on_front = y > YC
    t_front = np.clip((z - fz) / (SHOULDER_Z - fz), 0.0, 1.0)
    t_back = np.clip((z - bz) / (SHOULDER_Z - bz), 0.0, 1.0)
    # (an easing that leaves the cup steeply and comes over the shoulder's top flat, as a strap lies)
    ease = lambda t: 1.0 - (1.0 - t) ** 1.6  # noqa: E731
    x_front = fx + (SHOULDER_X - fx) * ease(t_front)
    x_back = bx + (SHOULDER_X - bx) * ease(t_back)
    across = np.where(on_front, half_width - np.abs(ax - x_front), half_width - np.abs(ax - x_back))
    along = np.where(on_front, z - fz, z - bz)
    return np.minimum(across, np.minimum(along, (SHOULDER_Z + 6.0) - z))


def top_parts(style, P):
    """The style's top as named parts, each a signed distance in cm (positive inside): 'cups' (on the front), 'band' and 'straps'."""
    x, y, z = P[..., 0], P[..., 1], P[..., 2]
    ax = np.abs(x)
    torso = ARM_X - ax
    parts = {}
    if style == "bra_thong":
        # an under-band of 1.8 cm all the way round, under the breasts' fold
        parts["band"] = np.minimum(np.minimum(z - (UNDERBUST_Z - 1.8), UNDERBUST_Z - z), torso)
        # a shaped cup per side over the lower two thirds of the breast: its bottom on the band, its top rising from a low gore to the
        # breast's point and on to the outer corner where the strap starts, its outer side curving down to the band at the side
        cup = [(0.0, UNDERBUST_Z - 0.2), (0.0, 121.0), (1.6, 121.8), (3.4, 124.0), (5.6, 126.6), (8.0, 127.7), (10.6, 127.6),
               (12.8, 126.6), (14.2, 124.4), (14.9, 121.6), (14.8, UNDERBUST_Z - 0.2), (7.4, UNDERBUST_Z - 0.4)]
        poly = catmull_rom(cup)
        parts["cups"] = np.maximum(polygon_sd(x, z, poly), polygon_sd(-x, z, poly))
        parts["straps"] = strap_sd(x, y, z, (12.6, 126.2), (11.2, UNDERBUST_Z - 0.9), 0.55)
    elif style == "bikini":
        # a string of 0.8 cm all the way round, and a separate triangle per side standing on it, its point on the breast's upper half
        parts["band"] = np.minimum(np.minimum(z - (UNDERBUST_Z - 0.8), UNDERBUST_Z - z), torso)
        tri = [(1.9, UNDERBUST_Z - 0.3), (5.0, UNDERBUST_Z - 0.4), (11.0, UNDERBUST_Z - 0.4), (14.0, UNDERBUST_Z - 0.3), (12.9, 123.6),
               (10.4, 128.2), (8.5, 130.6), (7.9, 130.6), (5.0, 126.8), (2.9, 122.8)]
        poly = catmull_rom(tri, 10)
        parts["cups"] = np.maximum(polygon_sd(x, z, poly), polygon_sd(-x, z, poly))
        parts["straps"] = strap_sd(x, y, z, (8.2, 130.0), (9.6, UNDERBUST_Z - 0.5), 0.35)
    return parts


def top_cover(style, P, with_dark=False):
    """How much each position is covered by the style's top (0..1); with_dark also how much of it is the hem grey (its band, its straps,
    a narrow trim along the cups' upper edges)."""
    y, z = P[..., 1], P[..., 2]
    parts = top_parts(style, P)
    if not parts:
        zero = np.zeros(P.shape[:-1])
        return (zero, zero) if with_dark else zero
    front = ramp((y - 4.0) * 0.6)
    cups = ramp(parts["cups"]) * front
    band = ramp(parts["band"])
    straps = ramp(parts["straps"])
    cover = np.maximum.reduce([cups, band, straps])
    if not with_dark:
        return cover
    trim = cups * (1.0 - ramp(parts["cups"] - TRIM_CM)) * ramp((z - (UNDERBUST_Z + 0.4)) * 2.0)
    dark = np.maximum.reduce([band, straps, trim])
    return cover, dark


def bottom_cover(style, P, with_dark=False):
    """How much each position is covered by the style's bottom (0..1); with_dark also how much of it is the hem grey (the strings)."""
    x, y, z = P[..., 0], P[..., 1], P[..., 2]
    ax = np.abs(x)
    front = y > YC
    w = front_weight(x, y)
    hips = ax < 26.0     # (never the arms or the hands: the strings end at the hip)
    if style == "bikini":
        top = (94.6 + 0.04 * ax) + w * ((92.6 + 0.10 * ax) - (94.6 + 0.04 * ax))
        # the leg openings run up and out: a low cut that widens towards the waist (narrower at the front than behind)
        half = (8.5 + 0.58 * (z - 84.0)) + w * ((4.6 + 0.58 * (z - 84.0)) - (8.5 + 0.58 * (z - 84.0)))
        # (the string's top edge is the panel's: one line along the waist)
        string = 0.5 - np.abs(z - (top - 0.5))
        panel = np.minimum(np.minimum(top - z, half - ax), np.full(z.shape, 9.0))
        side = np.where((ax > half - 1.0) & hips, string, -9.0)
        if with_dark:
            # (the panel's leg edges and waist edge carry the narrow trim, as the cups' edges do)
            trim = ramp(panel) * (1.0 - ramp(panel - TRIM_CM))
            return np.maximum(ramp(side), ramp(panel)), np.maximum(ramp(side) * (1.0 - ramp(panel)), trim)
        return np.maximum(ramp(side), ramp(panel))
    if style in ("bra_thong", "thong"):
        top = 98.2 + w * (95.6 - 98.2)
        string = 0.55 - np.abs(z - (top - 0.6))
        # front triangle: wide at the waist, a point at the groin
        half_front = np.clip(0.7 + (z - 84.0) * (8.2 / 11.6), 0.7, 8.9)
        tri_front = np.where(front, np.minimum(np.minimum(half_front - ax, top - z), z - 83.4), -9.0)
        # back: a patch widest at the top, then a strip between the cheeks
        half_back = np.clip(0.8 + (z - 90.0) * (5.2 / 8.2), 0.8, 6.0)
        tri_back = np.where(~front, np.minimum(np.minimum(half_back - ax, top - z), z - 80.0), -9.0)
        crotch = np.minimum(np.minimum(0.7 - ax, top - z), z - 80.0)
        # (the strings meet the triangles: they are 8.5 cm half-wide at the front and about 5.6 behind)
        sides = np.where((ax > 4.0 + 4.0 * w) & hips, string, -9.0)
        cover = np.maximum.reduce([ramp(tri_front), ramp(tri_back), ramp(crotch), ramp(sides)])
        if with_dark:
            # (the triangles' edges, along the legs too, carry the narrow trim: the front's and the back's, not the strip between the cheeks)
            trim = np.maximum(ramp(tri_front) * (1.0 - ramp(tri_front - TRIM_CM)), ramp(tri_back) * (1.0 - ramp(tri_back - TRIM_CM)))
            return cover, np.maximum(ramp(sides) * (1.0 - np.maximum(ramp(tri_front), ramp(tri_back))), trim)
        return cover
    return (np.zeros(x.shape), np.zeros(x.shape)) if with_dark else np.zeros(x.shape)


# ------------------------------------------------------------------------------------------------ styles
STYLES = ["sports_set", "briefs", "bra_thong", "bikini", "thong", "none"]
OWN_TOP = ("bra_thong", "bikini")      # a top of their own: a head mask each
CREATOR_LAYOUT = ("sports_set", "briefs")   # the print's hems taken from the Creator's own base colours
HEAD_COLOR = ("sports_set", "bra_thong", "bikini")   # a top on the head: a head print colour each


def make_style(style, base, Pb, Pf):
    """The style's body mask (RGBA) and, for a style with its own top, its head mask (B only), gutters filled."""
    body_has = ~np.isnan(Pb[..., 0])
    face_has = ~np.isnan(Pf[..., 0])
    if style == "sports_set":
        out = base.astype(np.float32).copy()
        for c in range(3):
            out[..., c] = clean_edge(out[..., c])
        out[..., 3] = 255.0
        return out, None
    out = np.zeros((SIZE, SIZE, 4), dtype=np.float32)
    out[..., 3] = 255.0
    if style == "none":
        return out, None
    g, b = base[..., 1].astype(np.float32), base[..., 2].astype(np.float32)
    Pb0 = np.nan_to_num(Pb)
    Pf0 = np.nan_to_num(Pf)
    has_top = style in OWN_TOP
    # R: the style's top on the body, its own shape (the Creator's top region has holes under a new style's cups)
    tcov_b = top_cover(style, Pb0) if has_top else np.zeros(g.shape)
    out[..., 0] = np.where(body_has, 255.0 * tcov_b, 0.0)
    # G: the bottom on the body: the Creator's briefs, or the style's own shape (the strings are not limited to the briefs' region)
    if style == "briefs":
        out[..., 1] = np.where(body_has, clean_edge(g), 0.0)
        # B: the Creator's trims of the briefs (the waistband, printed by itself above the briefs)
        out[..., 2] = np.where(body_has, clean_edge(b), 0.0)
    else:
        out[..., 1] = np.where(body_has, 255.0 * bottom_cover(style, Pb0), 0.0)
    # (every texel outside the body's islands is gutter for the body mask: the face material takes it only for a style without a top
    # of its own, whose top it never shows)
    rgb = push_pull(out[..., :3], body_has)
    out[..., :3] = np.where(body_has[..., None], out[..., :3], rgb)
    head = None
    if has_top:
        head = np.zeros((SIZE, SIZE, 4), dtype=np.float32)
        head[..., 3] = 255.0
        head[..., 2] = np.where(face_has, 255.0 * top_cover(style, Pf0), 0.0)
        filled = push_pull(head[..., :3], face_has)
        head[..., :3] = np.where(face_has[..., None], head[..., :3], filled)
    return out, head


def median5(img):
    """A 5 x 5 median (the weave's single-texel threads out, an edge kept where it is)."""
    stack = [np.roll(np.roll(img, dy, 0), dx, 1) for dy in range(-2, 3) for dx in range(-2, 3)]
    return np.median(np.stack(stack, 0), axis=0)


def gaussian(img, sigma):
    """A separable Gaussian blur (wrapping, as the texture does)."""
    r = max(1, int(3 * sigma))
    k = np.exp(-0.5 * (np.arange(-r, r + 1) / sigma) ** 2)
    k /= k.sum()
    out = img.astype(np.float32)
    for axis in (0, 1):
        acc = np.zeros_like(out)
        for i, w in enumerate(k):
            acc += w * np.roll(out, i - r, axis=axis)
        out = acc
    return out


def clean_edge(channel):
    """A mask channel (0..255) with its edge smoothed and made sharp again: no frayed texels along a printed edge, the edge where it was."""
    m = gaussian(channel.astype(np.float32) / 255.0, EDGE_SMOOTH_TEXELS)
    return np.clip((m - 0.5) * 3.0 + 0.5, 0.0, 1.0) * 255.0


def creator_hems(color_png):
    """Where the Creator's base colour is its hem grey (0..1): its luminance with the weave filtered out, through a smooth ramp."""
    rgb = np.asarray(Image.open(color_png).convert("RGB"), dtype=np.float32)
    if rgb.shape[0] != SIZE:
        rgb = np.asarray(Image.open(color_png).convert("RGB").resize((SIZE, SIZE), Image.BILINEAR), dtype=np.float32)
    lum = rgb[..., 0] * 0.2126 + rgb[..., 1] * 0.7152 + rgb[..., 2] * 0.0722
    lum = gaussian(median5(lum), 3.5)
    return np.clip((CREATOR_HEM_HI - lum) / (CREATOR_HEM_HI - CREATOR_HEM_LO), 0.0, 1.0)


def to_print(hem, covered):
    """The print's colour texture (1024, sRGB grey, A = 255): the hem share between the print grey and the hem grey, the texels outside
    the covered ones filled from them (so an edge and the lower mips never sample a colour that is not the print's)."""
    col = PRINT_GREY + (HEM_GREY - PRINT_GREY) * np.clip(hem, 0.0, 1.0)
    filled = push_pull(col[..., None].astype(np.float32), covered)[..., 0]
    col = np.where(covered, col, filled)
    small = col.reshape(SIZE // 2, 2, SIZE // 2, 2).mean(axis=(1, 3))
    rgba = np.zeros((SIZE // 2, SIZE // 2, 4), dtype=np.float32)
    rgba[..., :3] = small[..., None]
    rgba[..., 3] = 255.0
    return rgba


def print_color(style, mask, head, Pb, Pf, creator_body, creator_chest):
    """The print's colour on the body and (a style with a top) on the head. The Creator's set and briefs: the Creator's own hem layout
    (its body and chest base colours); the other styles: their drawn bands, straps, strings and trims."""
    body_has = ~np.isnan(Pb[..., 0])
    face_has = ~np.isnan(Pf[..., 0])
    covered = body_has & ((mask[..., 0] > 2) | (mask[..., 1] > 2) | (mask[..., 2] > 2))
    if style in CREATOR_LAYOUT:
        body_hem = creator_body
    else:
        P0 = np.nan_to_num(Pb)
        _, top_dark = top_cover(style, P0, with_dark=True)
        _, bottom_dark = bottom_cover(style, P0, with_dark=True)
        body_hem = np.maximum(top_dark, bottom_dark)
    body = to_print(body_hem, covered)
    head_rgba = None
    if style in HEAD_COLOR:
        m = head if head is not None else mask
        head_covered = face_has & (m[..., 2] > 2)
        if style in CREATOR_LAYOUT:
            head_hem = creator_chest
        else:
            _, head_hem = top_cover(style, np.nan_to_num(Pf), with_dark=True)
        head_rgba = to_print(head_hem, head_covered)
    return body, head_rgba


def preview(mask, head, Pb, Pf, name, out_dir):
    """The body (its mask) and the head's neck and chest (the face material's B) from the front, the back and the side."""
    W, H = 380, 560
    sheet = Image.new("RGB", (W * 3, H))
    layers = [(Pb, mask, False)]
    if head is not None:
        layers.append((Pf, head, True))
    imgs = [np.zeros((H, W, 3), dtype=np.float32) for _ in range(3)]
    depth = [np.full((H, W), -1e9, dtype=np.float32) for _ in range(3)]
    for P, m, is_head in layers:
        ok = ~np.isnan(P[..., 0])
        if is_head:
            ok &= np.nan_to_num(P[..., 2]) < 152
        pts = P[ok]
        col = m[ok][:, :3] / 255.0
        tint = np.tile(np.array([0.35, 0.3, 0.28]), (len(pts), 1))
        if is_head:
            tint[col[:, 2] > 0.5] = np.array([0.95, 0.55, 0.2])
        else:
            tint[col[:, 0] > 0.5] = np.array([0.9, 0.35, 0.35])
            tint[col[:, 1] > 0.5] = np.array([0.35, 0.85, 0.45])
            tint[(col[:, 0] <= 0.5) & (col[:, 1] <= 0.5) & (col[:, 2] > 0.5)] = np.array([0.4, 0.5, 0.95])
        for k, (axis, sign) in enumerate([(0, 1.0), (0, -1.0), (1, 1.0)]):
            if axis == 0:
                sx, sd = pts[:, 0] * sign, pts[:, 1] * sign
            else:
                sx, sd = pts[:, 1], -pts[:, 0]
            scale = H / 82.0
            ix = (W * 0.5 + sx * scale).astype(int)
            iy = (H - (pts[:, 2] - 70.0) * scale).astype(int)
            keep = (ix >= 1) & (ix < W - 1) & (iy >= 1) & (iy < H - 1)
            for dy in (-1, 0, 1):
                for dx in (-1, 0, 1):
                    xx, yy, dd, tt = ix[keep] + dx, iy[keep] + dy, sd[keep], tint[keep]
                    order = np.argsort(dd)
                    xx, yy, dd, tt = xx[order], yy[order], dd[order], tt[order]
                    nearer = dd >= depth[k][yy, xx]
                    imgs[k][yy[nearer], xx[nearer]] = tt[nearer]
                    depth[k][yy[nearer], xx[nearer]] = dd[nearer]
    for k in range(3):
        sheet.paste(Image.fromarray((imgs[k] * 255).astype(np.uint8)), (k * W, 0))
    sheet.save(os.path.join(out_dir, "preview_%s.png" % name))


def color_preview(mask, head, color, head_color, Pb, Pf, name, out_dir):
    """The print as it shows: the body and the head's neck from the front, the back and the side, skin where nothing is printed and the
    print's own grey where it is (hems darker), the head's part from the head's mask and colour."""
    W, H = 380, 560
    sheet = Image.new("RGB", (W * 3, H))
    skin = np.array([0.55, 0.38, 0.3])
    up = lambda c: np.repeat(np.repeat(c[..., 0], 2, 0), 2, 1) / 255.0  # noqa: E731
    layers = [(Pb, np.maximum.reduce([mask[..., 0], mask[..., 1], mask[..., 2]]) / 255.0, up(color), False)]
    if head_color is not None:
        layers.append((Pf, (head if head is not None else mask)[..., 2] / 255.0, up(head_color), True))
    imgs = [np.zeros((H, W, 3), dtype=np.float32) for _ in range(3)]
    depth = [np.full((H, W), -1e9, dtype=np.float32) for _ in range(3)]
    for P, cov, col, is_head in layers:
        ok = ~np.isnan(P[..., 0])
        if is_head:
            ok &= np.nan_to_num(P[..., 2]) < 152
        pts = P[ok]
        c = cov[ok][:, None]
        g = col[ok][:, None]
        tint = skin[None, :] * (1 - c) + np.repeat(g, 3, axis=1) * c
        for k, (axis, sign) in enumerate([(0, 1.0), (0, -1.0), (1, 1.0)]):
            if axis == 0:
                sx, sd = pts[:, 0] * sign, pts[:, 1] * sign
            else:
                sx, sd = pts[:, 1], -pts[:, 0]
            scale = H / 82.0
            ix = (W * 0.5 + sx * scale).astype(int)
            iy = (H - (pts[:, 2] - 70.0) * scale).astype(int)
            keep = (ix >= 1) & (ix < W - 1) & (iy >= 1) & (iy < H - 1)
            for dy in (-1, 0, 1):
                for dx in (-1, 0, 1):
                    xx, yy, dd, tt = ix[keep] + dx, iy[keep] + dy, sd[keep], tint[keep]
                    order = np.argsort(dd)
                    xx, yy, dd, tt = xx[order], yy[order], dd[order], tt[order]
                    nearer = dd >= depth[k][yy, xx]
                    imgs[k][yy[nearer], xx[nearer]] = tt[nearer]
                    depth[k][yy[nearer], xx[nearer]] = dd[nearer]
    for k in range(3):
        sheet.paste(Image.fromarray((np.clip(imgs[k], 0, 1) * 255).astype(np.uint8)), (k * W, 0))
    sheet.save(os.path.join(out_dir, "colorpreview_%s.png" % name))


def save(arr, path):
    Image.fromarray(np.clip(arr + 0.5, 0, 255).astype(np.uint8), "RGBA").save(path)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--base-mask", required=True)
    ap.add_argument("--mesh", required=True, help="prefix of the mwh.meshdump files: <prefix>_body_pos.bin, <prefix>_face_pos.bin, ...")
    ap.add_argument("--body-color", required=True, help="the Creator's 2k body underwear base colour (png, the body's UV space)")
    ap.add_argument("--chest-color", required=True, help="the Creator's 2k chest underwear base colour (png, the head's UV space)")
    ap.add_argument("--out", required=True)
    ap.add_argument("--preview", action="store_true")
    ap.add_argument("--styles", default=",".join(STYLES))
    args = ap.parse_args()
    os.makedirs(args.out, exist_ok=True)
    base = np.asarray(Image.open(args.base_mask).convert("RGBA"))
    if base.shape[0] != SIZE:
        base = np.asarray(Image.open(args.base_mask).convert("RGBA").resize((SIZE, SIZE), Image.BILINEAR))

    def load(part):
        pos = np.fromfile("%s_%s_pos.bin" % (args.mesh, part), dtype=np.float32).reshape(-1, 3)
        uv = np.fromfile("%s_%s_uv.bin" % (args.mesh, part), dtype=np.float32).reshape(-1, 2)
        idx = np.fromfile("%s_%s_idx.bin" % (args.mesh, part), dtype=np.uint32).reshape(-1, 3)
        return pos, uv, skin_triangles(args.mesh, part, idx)

    # (the head's skin section only: v2 of the cache; v1 rasterised the whole face mesh, whose teeth and eyes overwrote the neck)
    cache = os.path.join(args.out, "positions_v2.npz")
    if os.path.exists(cache):
        z = np.load(cache)
        Pb, Pf = z["body"], z["face"]
    else:
        pos, uv, idx = load("body")
        Pb = rasterise(pos, uv, idx, 1.0)
        pos, uv, idx = load("face")
        Pf = rasterise(pos, uv, idx, 0.0)
        np.savez_compressed(cache, body=Pb, face=Pf)
    print("texels with a body position: %d, with a head position: %d" % ((~np.isnan(Pb[..., 0])).sum(), (~np.isnan(Pf[..., 0])).sum()))
    creator_body = creator_hems(args.body_color)
    creator_chest = creator_hems(args.chest_color)
    for style in args.styles.split(","):
        mask, head = make_style(style, base, Pb, Pf)
        save(mask, os.path.join(args.out, "mask_%s.png" % style))
        line = "wrote mask_%s.png  R %.1f%%  G %.1f%%  B %.1f%%" % (style, 100 * (mask[..., 0] > 127).mean(), 100 * (mask[..., 1] > 127).mean(), 100 * (mask[..., 2] > 127).mean())
        if head is not None:
            save(head, os.path.join(args.out, "head_%s.png" % style))
            line += "; head_%s.png  B %.2f%%" % (style, 100 * (head[..., 2] > 127).mean())
        color, head_color = None, None
        if style != "none":
            color, head_color = print_color(style, mask, head, Pb, Pf, creator_body, creator_chest)
            save(color, os.path.join(args.out, "color_%s.png" % style))
            line += "; color_%s.png" % style
            if head_color is not None:
                save(head_color, os.path.join(args.out, "headcolor_%s.png" % style))
                line += "; headcolor_%s.png" % style
        print(line)
        if args.preview:
            preview(mask, head, Pb, Pf, style, args.out)
            if color is not None:
                color_preview(mask, head, color, head_color, Pb, Pf, style, args.out)


if __name__ == "__main__":
    sys.exit(main())
