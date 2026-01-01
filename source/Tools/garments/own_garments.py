"""The game's own garments (Docs/CYCLE7A.md, "Wardrobe"): a flared knee-length skirt and a loose sleeveless dress, designed and made here, no part of
them from anyone else's garment. For each of the 18 fixed body types:

  1. a pattern: rings round the body (its hull, so the cloth bridges the legs, the cleavage and the small of the back), fitted from the waistband to the
     hips (the skirt) or from the straps to under the bust (the dress), a cone below that is wider at the hem than the body
  2. draped: a small cloth simulation (position based dynamics on the pattern's grid, gravity, the body as a distance field) lets the cone fall into folds
  3. finished: the hem and the edges folded in (thickness), a pattern layout for the textures (each panel as it would be cut, so the weave is not
     stretched), side seams, skin weights of its own for the hanging part, a coarser simulation mesh with how far each point may swing, and per body
     vertex how the skin under it is drawn (culled under the fitted part, drawn in a little under the hanging part, whole beyond the hem)

  python own_garments.py --weights <prefix of an mwh.outfitdump> --out <folder> [--types f_med_nrw,...] [--garments FlaredSkirt,SwingDress] [--obj]

Needs numpy, scipy and numba. Reads Saved/MwhP2/bt_<type>_body_{pos,idx}.bin (mwh.meshdump of the fixed bodies) and the body's skin weights from any
mwh.outfitdump (<prefix>_bodyweights.bin, <prefix>_bodybones.txt: the topology is every body's). Writes <garment>_<type>.mwhg, read by MwhWardrobeData
-Mode=OwnGarments (FOwnGarmentFile there: the two must agree)."""
import argparse
import json
import multiprocessing
import os
import struct
import sys

import numpy as np
from numba import njit
from scipy import ndimage
from scipy.interpolate import RegularGridInterpolator
from scipy.spatial import ConvexHull, cKDTree

HERE = os.path.dirname(os.path.abspath(__file__))
SAVED = os.environ.get("MWH_SAVED") or os.path.join(HERE, "..", "..", "Saved")
REFERENCE = "f_med_nrw"
TYPES = sorted((g + "_" + h + "_" + w for g in "fm" for h in ("srt", "med", "tal") for w in ("unw", "nrw", "ovw")), key=lambda t: t != REFERENCE)
N = 180          # columns round the garment (column 0 at the left side seam, 45 in front, 90 at the right side seam, 135 behind)
SIM_STEP = 3     # a simulation column every 3 render columns
ARMS = ("upperarm", "lowerarm", "hand", "wrist", "index_", "middle_", "ring_", "pinky_", "thumb_")
VOXEL = 0.5


def smooth(x):
    x = np.clip(x, 0.0, 1.0)
    return x * x * (3.0 - 2.0 * x)


# ---------------------------------------------------------------------------------------------------------------------
# The body

class Skin:
    """The body's skin weights and landmarks as vertex sets of its topology, the same on every type"""

    def __init__(self, prefix):
        self.prefix = prefix
        w = np.fromfile(prefix + "_bodyweights.bin", np.uint8).reshape(-1, 60)
        self.bones = w[:, :48].copy().view(np.uint32).reshape(-1, 12)
        self.weights = w[:, 48:].astype(np.float32) / 255.0
        self.names = [line.split()[1] for line in open(prefix + "_bodybones.txt")]
        self.arm = self.share(lambda n: n.startswith(ARMS))
        self.thigh = self.share(lambda n: n.startswith("thigh"))
        self.calf = self.share(lambda n: n.startswith("calf"))
        self.leg = {s: self.share(lambda n: n.startswith(("thigh", "calf", "foot", "ball")) and n.endswith("_" + s)) for s in "lr"}

    def share(self, rule):
        mask = np.array([rule(n) for n in self.names], np.float32)
        return (mask[self.bones] * self.weights).sum(1)


def main_joint(name, names):
    """The joint of names a bone's skin goes with: itself, or the one its helper joints hang from"""
    side = name[-2:] if name[-2:] in ("_l", "_r") else ""
    for start, to in (("thigh", "thigh"), ("calf", "thigh"), ("foot", "thigh"), ("ball", "thigh"), ("clavicle", "clavicle"), ("upperarm", "clavicle"), ("spine_04_lat", "spine_04")):
        if name.startswith(start) and side:
            return names.index(to if to in names else to + side)
    return names.index(name) if name in names else names.index("neck_01") if name.startswith(("neck", "head")) else 0


def load_body(kind, part="body"):
    f = os.path.join(SAVED, "MwhP2", "bt_%s_%s_" % (kind, part))
    return np.fromfile(f + "pos.bin", np.float32).reshape(-1, 3).astype(np.float64), np.fromfile(f + "idx.bin", np.uint32).reshape(-1, 3).astype(np.int64)


def slice_points(pos, tris, z):
    """Where the triangles cross the plane at z"""
    t = pos[tris]
    d = t[:, :, 2] - z
    out = []
    for a, b in ((0, 1), (1, 2), (2, 0)):
        m = (d[:, a] <= 0) != (d[:, b] <= 0)
        k = d[m, a] / (d[m, a] - d[m, b])
        out.append((t[m, a] + (t[m, b] - t[m, a]) * k[:, None])[:, :2])
    return np.concatenate(out)


def perimeter(points):
    h = ConvexHull(points)
    return h.area   # (in 2D the area is the perimeter)


class Landmarks:
    """Heights (cm) every type has at the same places of the body's topology"""

    def __init__(self, skin):
        pos, tris = load_body(REFERENCE)
        trunk = tris[(skin.arm[tris] < 0.5).all(1)]
        centre = (np.abs(pos[:, 0]) < 0.8) & (skin.arm < 0.1)
        crotch = pos[centre, 2].min()
        pit = (skin.arm > 0.25) & (skin.arm < 0.75)
        low = np.argsort(pos[pit, 2])[:24]
        self.armpit = np.where(pit)[0][low]
        zpit = pos[self.armpit, 2].mean()
        zs = np.arange(crotch + 14.0, zpit - 9.0, 0.5)
        waist = zs[int(np.argmin([perimeter(slice_points(pos, trunk, z)) for z in zs]))]
        body = skin.arm < 0.1
        self.waist = np.where(body & (np.abs(pos[:, 2] - waist) < 0.8))[0]
        self.crotch = np.where(centre & (pos[:, 2] < crotch + 0.6))[0]
        self.knee = np.where((skin.thigh > 0.4) & (skin.calf > 0.4))[0]
        zs = np.arange(crotch, crotch + 14.0, 0.5)
        hip = zs[int(np.argmax([perimeter(slice_points(pos, trunk, z)) for z in zs]))]
        self.hip = np.where(body & (np.abs(pos[:, 2] - hip) < 0.8))[0]

    def of(self, pos):
        return {k: float(pos[getattr(self, k), 2].mean()) for k in ("armpit", "waist", "crotch", "knee", "hip")}


class Fields:
    """The body as signed distance fields on a grid (cm, positive outside): hull is the trunk's and both legs' hull slice by slice (what cloth hangs round),
    solid the trunk's hull and each leg's own (what cloth lies on). No arms"""

    def __init__(self, pos, tris, skin, marks, low, head):
        trunk = tris[(skin.arm[tris] < 0.5).all(1)]
        legs = {s: trunk[(skin.leg[s][trunk] > 0.5).all(1)] for s in "lr"}
        top = pos[skin.arm < 0.5, 2].max() + 6.0
        self.x = np.arange(-40.0, 40.01, VOXEL)
        self.y = np.arange(-34.0, 42.01, VOXEL)
        self.z = np.arange(low, top, VOXEL)
        gx, gy = np.meshgrid(self.x, self.y, indexing="ij")
        flat = np.stack([gx.ravel(), gy.ravel()], 1)

        def inside(points):
            if len(points) < 6:
                return np.zeros(gx.shape, bool)
            eq = ConvexHull(points).equations
            return ((flat @ eq[:, :2].T + eq[:, 2]) <= 0).all(1).reshape(gx.shape)

        hull = np.zeros(gx.shape + (len(self.z),), np.float32)
        solid = np.zeros_like(hull)
        for k, z in enumerate(self.z):
            whole = slice_points(pos, trunk, z)
            hull[:, :, k] = inside(whole)
            if z >= marks["crotch"] + 1.0:
                solid[:, :, k] = hull[:, :, k]
            else:
                solid[:, :, k] = inside(slice_points(pos, legs["l"], z)) | inside(slice_points(pos, legs["r"], z))
        # (the skin a strap lies on: the body and the neck, which is the head's mesh)
        neck = head[0][:, 2] < pos[:, 2].max() + 8.0
        self.normals = np.concatenate([vertex_normals(pos, tris), vertex_normals(*head)[neck]])
        self.pos = np.concatenate([pos, head[0][neck]])
        self.tree = cKDTree(self.pos)
        self.skin, self.body_count = skin, len(pos)
        self.hull = self.distance(hull, 1.6)
        self.solid = self.distance(solid, 1.0)

    def distance(self, solid, sigma):
        full = ndimage.gaussian_filter(solid, sigma) > 0.5
        d = (ndimage.distance_transform_edt(~full) - ndimage.distance_transform_edt(full)) * VOXEL
        return RegularGridInterpolator((self.x, self.y, self.z), ndimage.gaussian_filter(d, 1.0).astype(np.float64), bounds_error=False, fill_value=20.0)

    def off_skin(self, p, least, most=None, share=1.0):
        """The points kept off the skin itself (the fields are rounder than it): nearer than least go out to it, farther than most come in by share"""
        out = p.copy()
        for _ in range(3):
            d, i = self.tree.query(out, k=4)
            w = 1.0 / (d + 0.05)
            w /= w.sum(1, keepdims=True)
            n = (self.normals[i] * w[..., None]).sum(1)
            n /= np.maximum(np.linalg.norm(n, axis=1, keepdims=True), 1e-9)
            h = np.einsum("ij,ij->i", out - (self.pos[i] * w[..., None]).sum(1), n)
            move = np.where((h < least) & (h > -4.0), least - h, 0.0)
            if most is not None:
                move = np.where(h > most, share * (most - h), move)
            out += move[:, None] * n
        return out

    def ring(self, z, centre, level, field=None, angles=None):
        """The radius at each column's angle at which the field reaches level, from the centre (x 0, y centre) outward"""
        field = field or self.hull
        a = 2.0 * np.pi * np.arange(N) / N if angles is None else angles
        r = np.arange(2.0, 44.0, 0.25)
        p = np.stack([np.outer(np.cos(a), r), centre + np.outer(np.sin(a), r), np.full((len(a), len(r)), z)], 2)
        v = field(p.reshape(-1, 3)).reshape(len(a), len(r))
        out = np.zeros(len(a))
        for i in range(len(a)):
            below = np.where(v[i] < level)[0]
            k = min(below[-1], len(r) - 2) if len(below) else 0
            t = np.clip((level - v[i, k]) / max(v[i, k + 1] - v[i, k], 1e-6), 0, 1)
            out[i] = r[k] + 0.25 * t
        return out


# ---------------------------------------------------------------------------------------------------------------------
# The drape

@njit(cache=True)
def _solve(p, q, inv, ia, ib, rest, stiff, field, origin, h, steps, iters, gravity, thickness, friction, damping):
    nx, ny, nz = field.shape
    for step in range(steps):
        for i in range(len(p)):
            if inv[i] > 0:
                for c in range(3):
                    v = (p[i, c] - q[i, c]) * damping
                    q[i, c] = p[i, c]
                    p[i, c] += v
                p[i, 2] -= gravity
        for it in range(iters):
            for k in range(len(ia)):
                a, b = ia[k], ib[k]
                w = inv[a] + inv[b]
                if w == 0:
                    continue
                dx, dy, dz = p[b, 0] - p[a, 0], p[b, 1] - p[a, 1], p[b, 2] - p[a, 2]
                d = np.sqrt(dx * dx + dy * dy + dz * dz)
                if d < 1e-9:
                    continue
                s = stiff[k]
                if s < 0:
                    # (a bend: it only pushes)
                    if d >= rest[k]:
                        continue
                    s = -s
                elif s >= 0.99 and d < rest[k]:
                    s *= 0.35
                f = s * (d - rest[k]) / (d * w)
                p[a, 0] += inv[a] * f * dx; p[a, 1] += inv[a] * f * dy; p[a, 2] += inv[a] * f * dz
                p[b, 0] -= inv[b] * f * dx; p[b, 1] -= inv[b] * f * dy; p[b, 2] -= inv[b] * f * dz
            for i in range(len(p)):
                if inv[i] == 0:
                    continue
                gx, gy, gz = (p[i, 0] - origin[0]) / h, (p[i, 1] - origin[1]) / h, (p[i, 2] - origin[2]) / h
                x, y, z = int(gx), int(gy), int(gz)
                if x < 1 or y < 1 or z < 1 or x > nx - 3 or y > ny - 3 or z > nz - 3:
                    continue
                fx, fy, fz = gx - x, gy - y, gz - z

                def_v = 0.0
                grad0 = grad1 = grad2 = 0.0
                for cx in range(2):
                    for cy in range(2):
                        for cz in range(2):
                            f = field[x + cx, y + cy, z + cz]
                            wx = fx if cx else 1 - fx
                            wy = fy if cy else 1 - fy
                            wz = fz if cz else 1 - fz
                            def_v += f * wx * wy * wz
                            grad0 += f * (1 if cx else -1) * wy * wz
                            grad1 += f * (1 if cy else -1) * wx * wz
                            grad2 += f * (1 if cz else -1) * wx * wy
                if def_v < thickness:
                    g = np.sqrt(grad0 * grad0 + grad1 * grad1 + grad2 * grad2)
                    if g < 1e-6:
                        continue
                    n0, n1, n2 = grad0 / g, grad1 / g, grad2 / g
                    out = thickness - def_v
                    p[i, 0] += out * n0; p[i, 1] += out * n1; p[i, 2] += out * n2
                    m0, m1, m2 = p[i, 0] - q[i, 0], p[i, 1] - q[i, 1], p[i, 2] - q[i, 2]
                    along = m0 * n0 + m1 * n1 + m2 * n2
                    p[i, 0] -= friction * (m0 - along * n0)
                    p[i, 1] -= friction * (m1 - along * n1)
                    p[i, 2] -= friction * (m2 - along * n2)


def drape(p, held, links, field, thickness, steps=1100, iters=14):
    """The grid's points under gravity over the body: links (a, b, rest, stiffness); held points stay"""
    p, inv = p.copy(), np.where(held, 0.0, 1.0)
    order = np.random.default_rng(7).permutation(len(links[0]))
    ia, ib, rest, stiff = (np.asarray(x)[order] for x in links)
    origin = np.array([field.grid[0][0], field.grid[1][0], field.grid[2][0]])
    # (a quick fall that is damped, then a slow settling)
    for n, damping, g in ((steps, 0.985, 0.030), (steps // 2, 0.93, 0.012)):
        q = p.copy()
        _solve(p, q, inv, ia.astype(np.int64), ib.astype(np.int64), rest.astype(np.float64), stiff.astype(np.float64), field.values.astype(np.float64), origin, VOXEL,
               n, iters, g, thickness, 0.25, damping)
    return p


def grid_links(ids, wide, tall):
    """The links of a grid of rows x columns closed round: ids per place (-1: none), wide / tall the pattern's edge lengths ([row] / [row])"""
    a, b, r, s = [], [], [], []

    def add(x, y, rest, k):
        m = (x >= 0) & (y >= 0)
        a.append(x[m]); b.append(y[m]); r.append(np.broadcast_to(rest, x.shape)[m]); s.append(np.full(int(m.sum()), k))
    rows = len(ids)
    right = np.roll(ids, -1, 1)
    add(ids, right, wide[:, None], 1.0)
    # (the cloth's stiffness against folds narrower than about twelve columns)
    for step, k in ((2, 0.08), (4, 0.12), (6, 0.12)):
        add(ids, np.roll(ids, -step, 1), 0.985 * step * wide[:, None], -k)
    add(ids[:-1], ids[1:], tall[:-1, None], 1.0)
    down = np.concatenate([[0], np.cumsum(tall[:-1])])
    for step, k in ((2, 0.10), (4, 0.15), (7, 0.15)):
        add(ids[:-step], ids[step:], 0.985 * (down[step:] - down[:-step])[:, None], -k)
    middle = 0.5 * (wide[:-1] + wide[1:])
    skew = np.sqrt(tall[:-1] ** 2 + wide[:-1] * wide[1:])[:, None]
    assert rows == len(wide) and len(middle) == rows - 1
    add(ids[:-1], right[1:], skew, 0.25)
    add(right[:-1], ids[1:], skew, 0.25)
    return [np.concatenate(x) for x in (a, b, r, s)]


# ---------------------------------------------------------------------------------------------------------------------
# The garments

class Garment:
    """What a design gives: P rows x N x 3 (NaN: no cloth), the arc length down each row, the flare's pattern, and per row / point its rules"""


def flare_rows(field, fields_level, centre, z_from, ring_from, length, slope, count, seed, waves):
    """A cone hung from a ring (its pattern: every row its edge lengths), as the drape's start: folds begun as a few low waves"""
    alpha = np.arcsin(min(slope / (2.0 * np.pi), 0.95))
    s = np.linspace(0.0, length, count + 1)[1:]
    a = 2.0 * np.pi * np.arange(N) / N
    rng = np.random.default_rng(seed)
    wave = sum(rng.uniform(0.6, 1.0) * np.cos(n * a + rng.uniform(0, 2 * np.pi)) for n in waves)
    wave /= np.abs(wave).max()
    rows = []
    for d in s:
        r = ring_from + np.sin(alpha) * d + 2.2 * wave * smooth(d / length)
        rows.append(np.stack([r * np.cos(a), centre + r * np.sin(a), np.full(N, z_from - np.cos(alpha) * d)], 1))
    return np.array(rows), s


def flare_widths(first, slope, length, count, ramp):
    """A row's edge length by its distance down the flare: the slope (cm of ring per cm down) comes in over the first ramp cm"""
    d = np.linspace(0.0, length, 400)
    grown = np.concatenate([[0], np.cumsum(slope * smooth(d[1:] / ramp) * (d[1] - d[0]))])
    return first + np.interp(length * np.arange(1, count + 1) / count, d, grown) / N


def ring_lengths(row):
    return np.linalg.norm(np.roll(row, -1, 0) - row, axis=1).mean()


def flared_skirt(fields, marks, scale):
    """A waistband at the waist, fitted over the hips, half a circle of flare from there to just over the knee"""
    ease = 0.75
    band = 3.6 * scale
    z_top = marks["waist"] + 0.4 * band
    z_fit = marks["hip"] + 1.0 * scale     # the flare starts here
    z_hem = marks["knee"] + 3.0 * scale
    fitted = np.linspace(z_top, z_fit, 24)
    centre = 0.5 * float(np.mean([fields.ring(z, 3.0, 0.0)[45] - fields.ring(z, 3.0, 0.0)[135] for z in (marks["hip"], marks["waist"])])) + 3.0
    a = 2.0 * np.pi * np.arange(N) / N
    rings = np.array([fields.ring(z, centre, ease) for z in fitted])
    # (hung, not wrapped: a ring never goes in under the one above it, a belly's or a hip's, and the ring's bumps are ironed out)
    for r in range(1, len(rings)):
        rings[r] = np.maximum(rings[r], rings[r - 1] - 0.06)
    rings = ndimage.gaussian_filter(rings, (1.2, 2.0), mode=("nearest", "wrap"))
    top = np.stack([rings * np.cos(a), centre + rings * np.sin(a), np.repeat(fitted[:, None], N, 1)], 2)
    length = (z_fit - z_hem) * 1.02
    slope = 3.0
    count = 32
    low, _ = flare_rows(fields.solid, ease, centre, z_fit, rings[-1], length, slope, count, 11, (7, 8, 9))
    P = np.concatenate([top, low])
    fit_rows = len(top)
    tall = np.array([np.linalg.norm(P[r + 1] - P[r], axis=1).mean() for r in range(len(P) - 1)] + [0.0])
    wide = np.array([ring_lengths(P[r]) for r in range(fit_rows)] + list(flare_widths(ring_lengths(top[-1]), slope, length, count, 15.0)))
    ids = np.arange(P.shape[0] * N).reshape(-1, N)
    held = np.zeros(P.shape[:2], bool)
    # (the waistband, and behind, in the small of the back, to the top of the seat: lower down it hangs)
    behind = 0.5 - 0.5 * np.sin(2.0 * np.pi * np.arange(N) / N)
    held[:] = np.arange(len(P))[:, None] < 5 + (fit_rows - 13) * smooth((behind - 0.35) / 0.4)[None]
    out = drape(P.reshape(-1, 3), held.ravel(), grid_links(ids, wide, tall), fields.solid, 0.7).reshape(P.shape)
    out = fields.off_skin(out.reshape(-1, 3), 0.6).reshape(P.shape)
    g = Garment()
    g.P, g.ids, g.tall, g.wide, g.fit_rows, g.centre = out, ids, tall, wide, fit_rows, centre
    g.band_rows = 4
    g.free_from = fit_rows - 1          # (rows above keep to the skin)
    g.free_over = 17.0 * scale          # cm down from there to the whole swing
    g.swing = 34.0 * scale
    g.slope = slope
    g.kind = "skirt"
    return g


def swing_dress(fields, marks, scale):
    """Wide straps, a scooped neck, fitted to the bust and loose from there: it hangs from the bust and the shoulder blades to a hand over the knee"""
    ease = 0.9
    z0 = marks["armpit"] - 3.0 * scale
    z_hem = marks["knee"] + 10.0 * scale
    a = 2.0 * np.pi * np.arange(N) / N
    mid = fields.ring(z0, 3.0, 0.0)
    centre = 3.0 + 0.5 * (mid[45] - mid[135])
    # the body of the dress: fitted rings to under the bust's fullest place, then the cone
    zs = np.arange(z0, z0 - 14.0 * scale, -1.0)
    fullest = zs[max(range(len(zs)), key=lambda k: fields.ring(zs[k], centre, ease)[30:61].mean())]
    fit = np.linspace(z0, min(fullest, z0 - 3.0 * scale) - 2.0 * scale, 8)
    rings = np.array([fields.ring(z, centre, ease) for z in fit])
    for r in range(1, len(rings)):
        rings[r] = np.maximum(rings[r], rings[r - 1] - 0.03)
    rings = ndimage.gaussian_filter(rings, (1.0, 2.5), mode=("nearest", "wrap"))
    top = np.stack([rings * np.cos(a), centre + rings * np.sin(a), np.repeat(fit[:, None], N, 1)], 2)
    length = (fit[-1] - z_hem) * 1.02
    slope = 1.9
    count = 50
    low, _ = flare_rows(fields.solid, ease, centre, fit[-1], rings[-1], length, slope, count, 23, (6, 7, 8))
    lower = np.concatenate([top, low])
    # (the armhole's bottom is round: the ring dips at the sides)
    first, last = 12, 24                                     # the strap's columns from the armhole's edge to the neck's (of the front's 0..45 half)
    aside = np.minimum(np.arange(N) % 90, 90 - np.arange(N) % 90)
    dip = 2.6 * scale * np.sqrt(np.clip(1.0 - (aside / float(first + 1)) ** 2, 0, 1))
    fade = 1.0 - smooth(np.arange(len(lower)) / 9.0)
    lower[:, :, 2] -= fade[:, None] * dip[None]

    # the yoke: over each shoulder from the front ring to the back ring, along the body's profile in the plane of each x
    crest_neck, crest_arm = 7.6 * scale, 13.2 * scale
    front_rows, strap_rows = 9, 11
    xs = np.arange(0.0, 26.0, 0.5)
    alpha = np.linspace(0.0, np.pi, 91)
    profile = np.zeros((len(xs), len(alpha), 3))
    for i, x in enumerate(xs):
        r = np.arange(1.0, 40.0, 0.25)
        q = np.stack([np.full((len(alpha), len(r)), x), centre + np.outer(np.cos(alpha), r), z0 + np.outer(np.sin(alpha), r)], 2)
        v = fields.hull(q.reshape(-1, 3)).reshape(len(alpha), len(r))
        for k in range(len(alpha)):
            below = np.where(v[k] < ease)[0]
            j = min(below[-1], len(r) - 2) if len(below) else 0
            t = np.clip((ease - v[k, j]) / max(v[k, j + 1] - v[k, j], 1e-6), 0, 1)
            profile[i, k] = (x, centre + np.cos(alpha[k]) * (r[j] + 0.25 * t), z0 + np.sin(alpha[k]) * (r[j] + 0.25 * t))
    profile = ndimage.gaussian_filter(profile, (1.5, 1.5, 0), mode="nearest")
    # per x the front half (from the ring up to the crest) and the back half, by arc length
    halves = np.zeros((2, len(xs), 41, 3))
    for i in range(len(xs)):
        crest = int(np.argmax(profile[i, :, 2]))
        for h, line in enumerate((profile[i, :crest + 1], profile[i, crest:][::-1])):
            d = np.concatenate([[0], np.cumsum(np.linalg.norm(np.diff(line, axis=0), axis=1))]) if len(line) > 1 else np.zeros(1)
            t = np.linspace(0, d[-1], 41)
            for c in range(3):
                halves[h, i, :, c] = np.interp(t, d, line[:, c])

    def at(half, x, f):
        """The surface at |x| and at the share f of the way up (arrays)"""
        u, w = np.clip(np.abs(x) / 0.5, 0, len(xs) - 1.001), np.clip(f, 0, 1) * 40 * 0.9999
        i, k = u.astype(int), w.astype(int)
        fu, fw = (u - i)[..., None], (w - k)[..., None]
        H = halves[half]
        p = (H[i, k] * (1 - fu) + H[i + 1, k] * fu) * (1 - fw) + (H[i, k + 1] * (1 - fu) + H[i + 1, k + 1] * fu) * fw
        p[..., 0] = x
        return p

    rows_up = front_rows + strap_rows
    yoke = np.full((2, rows_up + 1, N, 3), np.nan)
    neck_share = (0.50, 0.70)                                # how far up the front's and the back's neckline is in the middle
    for half in range(2):
        for j in range(first, 91 - first):
            col = j if half == 0 else (N - j) % N
            side = 1.0 if j < 45 else -1.0
            m = min(j, 90 - j)                               # 12 (armhole) .. 45 (the middle)
            base = lower[0, col]
            strap = np.clip((m - first) / float(last - first), 0, 1)      # 0 at the armhole's edge, 1 at the neck's
            inner = np.clip((m - last) / float(45 - last), 0, 1)          # 0 at the strap, 1 in the middle
            x_crest = crest_arm + (crest_neck - crest_arm) * strap
            f_neck = neck_share[half] + (1.0 - neck_share[half]) * 0.36 * (1.0 - inner) ** 2.2
            for k in range(rows_up + 1):
                if k > front_rows and m > last:
                    continue
                f = f_neck * k / front_rows if k <= front_rows else f_neck + (1 - f_neck) * (k - front_rows) / strap_rows
                pull = 1.0 - (1.0 - min(f / 0.62, 1.0)) ** 2.0
                x_end = x_crest if m <= last else crest_neck * 1.12 * (1.0 - inner)
                x = abs(base[0]) + (x_end - abs(base[0])) * (pull if m <= last else pull * 0.55)
                p = at(half, np.array([x]), np.array([f]))[0]
                p[0] = side * x
                # (from the ring's own point into the profile's surface over the first rows)
                q = smooth(k / 3.0)
                yoke[half, k, col] = base * (1 - q) + p * q if k < 3 else p
    # rows from the crest down: yoke rows (front and back share the crest), then the rings
    up = np.full((rows_up, N, 3), np.nan)
    for half in range(2):
        for k in range(1, rows_up + 1):
            row = rows_up - k
            m = ~np.isnan(yoke[half, k, :, 0])
            up[row, m] = yoke[half, k, m]
    # (the shoulder seam: the front's and the back's crest columns meet at one point)
    for j in list(range(first, last + 1)) + list(range(90 - last, 91 - first)):
        k = (N - j) % N
        up[0, j] = up[0, k] = 0.5 * (up[0, j] + up[0, k])
    P = np.concatenate([up, lower])
    # the yoke ironed by its own grid (a rim along itself), kept off the skin and, over the shoulder, on it
    lying = np.full((rows_up + 6, N), 9.0)
    lying[:strap_rows + 1] = (0.85 + 5.0 * smooth(np.arange(strap_rows + 1) / float(strap_rows)) ** 2)[:, None]
    for turn in range(14):
        Q = P[:rows_up + 6].copy()
        ok = ~np.isnan(Q[:, :, 0])
        gone = np.full((1, N, 3), np.nan)
        pairs = [0.5 * (np.roll(Q, 1, 1) + np.roll(Q, -1, 1)), 0.5 * (np.concatenate([gone, Q[:-1]]) + np.concatenate([Q[1:], gone]))]
        # (over the shoulder seam the row above the crest is the back's first row, and the other way round)
        back = Q[1, (N - np.arange(N)) % N]
        pairs[1][0] = 0.5 * (back + Q[1])
        there = [~np.isnan(x[:, :, 0]) for x in pairs]
        mean = sum(np.where(t[..., None], x, 0.0) for x, t in zip(pairs, there)) / np.maximum(sum(t.astype(float) for t in there), 1.0)[..., None]
        m = ok & (there[0] | there[1])
        m[-1] = False
        P[:rows_up + 6][m] = 0.5 * Q[m] + 0.5 * mean[m]
        P[:rows_up + 6][ok] = fields.off_skin(P[:rows_up + 6][ok], 0.75, lying[ok], 0.5)
    ids = np.where(np.isnan(P[:, :, 0]), -1, 0)
    ids[ids == 0] = np.arange(int((ids == 0).sum()))
    flat = P[~np.isnan(P[:, :, 0])]
    # (the shoulder seam's two columns are one point of the simulation)
    base_row = rows_up
    fit_rows = rows_up + len(top)
    held = np.zeros(P.shape[:2], bool)
    held[:rows_up + 3] = True          # (the yoke; the rest lies on the bust)
    tall = np.array([np.nanmean(np.linalg.norm(P[r + 1] - P[r], axis=1)) for r in range(len(P) - 1)] + [0.0])
    wide = np.array([np.nanmean(np.linalg.norm(np.roll(P[r], -1, 0) - P[r], axis=1)) for r in range(fit_rows)]
                    + list(flare_widths(ring_lengths(top[-1]), slope, length, count, 20.0)))
    links = grid_links(ids, wide, tall)
    out = fields.off_skin(drape(flat, held[~np.isnan(P[:, :, 0])], links, fields.solid, 0.8), 0.6)
    P[~np.isnan(P[:, :, 0])] = out
    g = Garment()
    g.P, g.ids, g.tall, g.wide, g.fit_rows, g.centre = P, ids, tall, wide, fit_rows, centre
    g.band_rows = 0
    g.free_from = fit_rows - 1
    g.free_over = 26.0 * scale
    g.swing = 34.0 * scale
    g.slope = slope
    g.kind = "dress"
    g.first, g.last, g.rows_up, g.front_rows = first, last, rows_up, front_rows
    return g


DESIGNS = {"FlaredSkirt": flared_skirt, "SwingDress": swing_dress}


# ---------------------------------------------------------------------------------------------------------------------
# Finishing: the render mesh, the simulation mesh, the weights, the skin under it

def quads(ids):
    """The grid's cells whose four corners exist (closed round), as index quads (row, column of the upper left corner too)"""
    r, c = np.meshgrid(np.arange(len(ids) - 1), np.arange(N), indexing="ij")
    a, b, d, e = ids[:-1], np.roll(ids, -1, 1)[:-1], ids[1:], np.roll(ids, -1, 1)[1:]
    m = (a >= 0) & (b >= 0) & (d >= 0) & (e >= 0)
    return np.stack([a[m], b[m], e[m], d[m]], 1), r[m], c[m]


def vertex_normals(p, tris):
    n = np.zeros_like(p)
    f = np.cross(p[tris[:, 2]] - p[tris[:, 0]], p[tris[:, 1]] - p[tris[:, 0]])   # (Unreal's winding: (C - A) x (B - A) points out)
    for k in range(3):
        np.add.at(n, tris[:, k], f)
    return n / np.maximum(np.linalg.norm(n, axis=1, keepdims=True), 1e-9)


def quad_tris(q):
    """Two triangles a quad, wound as Unreal's front faces when the quad goes left to right, then down (seen from outside)"""
    return np.concatenate([q[:, [0, 1, 2]], q[:, [0, 2, 3]]])


def pattern_uv(g):
    """Each point's place on its panel as cut (cm): the front panel's and the back panel's, a sector of a ring where the garment flares"""
    P, rows = g.P, len(g.P)
    down = np.concatenate([[0], np.cumsum(g.tall[:-1])])
    hem_arc, spread = down[-1], g.slope / 2.0               # radians of a panel's sector
    half_hem = g.wide[-1] * N / 2.0
    rho0 = max(half_hem / spread - hem_arc, 4.0)
    uv = np.full((2, rows, N + 1, 2), np.nan)                # [panel][row][0..90 from its left seam]
    for panel in range(2):
        cols = (np.arange(0, 91) + 90 * panel) % N
        for r in range(rows):
            line = P[r, cols]
            ok = ~np.isnan(line[:, 0])
            if r >= g.fit_rows - 1:
                across = (np.arange(91) - 45.0) * g.wide[r]
            else:
                step = np.linalg.norm(np.diff(line, axis=0), axis=1)
                step = np.where(np.isnan(step), np.nanmean(step) if ok.any() else 0.0, step)
                across = np.concatenate([[0], np.cumsum(step)])
                across -= across[45]
            rho = rho0 + down[r]
            phi = across / rho
            uv[panel, r, :91, 0] = rho * np.sin(phi)
            uv[panel, r, :91, 1] = rho * np.cos(phi) - rho0
            uv[panel, r, :91][~ok] = np.nan
    return uv, cols


def finish(g, body, kind, layout=None):
    pos, tris, skin, marks = body
    P, ids = g.P, g.ids
    rows = len(P)
    have = ids >= 0
    if g.kind == "dress":
        # (one point where the front meets the back at the shoulder)
        weld = ids.copy()
        for j in list(range(g.first, g.last + 1)) + list(range(90 - g.last, 91 - g.first)):
            weld[0, (N - j) % N] = weld[0, j]
    else:
        weld = ids
    flat = np.zeros((int(ids.max()) + 1, 3))
    flat[ids[have]] = P[have]
    q, qr, qc = quads(weld)
    normal = vertex_normals(flat, quad_tris(q))
    if g.kind == "dress":
        for j in list(range(g.first, g.last + 1)) + list(range(90 - g.last, 91 - g.first)):
            normal[ids[0, (N - j) % N]] = normal[ids[0, j]]

    # ---- render vertices: per panel its own (the side seams are cut in the layout), then the edges folded in
    # (the reference body's layout for every body: one set of textures)
    uv = pattern_uv(g)[0] if layout is None else layout
    span = np.nanmax(uv.reshape(-1, 2), 0) - np.nanmin(uv.reshape(-1, 2), 0)
    lo = np.nanmin(uv.reshape(-1, 2), 0)
    margin = 4.0
    cell = np.array([span[0] + 2 * margin, span[1] + 2 * margin + 4.0])
    size = max(2 * cell[0], cell[1])                          # both panels beside each other on a square
    vid = np.full((2, rows, 91), -1)
    pos_out, nor_out, uv_out, src = [], [], [], []

    def add(p, n, t, s):
        pos_out.append(p); nor_out.append(n); uv_out.append(t); src.append(s)
        return len(pos_out) - 1
    place = lambda panel, t: ((t[0] - lo[0] + margin + panel * cell[0]) / size, (t[1] - lo[1] + margin) / size)
    for panel in range(2):
        for r in range(rows):
            for k in range(91):
                c = (k + 90 * panel) % N
                if ids[r, c] >= 0:
                    vid[panel, r, k] = add(flat[ids[r, c]], normal[ids[r, c]], place(panel, uv[panel, r, k]), ids[r, c])
    faces = []
    for r, c in zip(qr, qc):
        panel = 0 if c < 90 else 1
        k = c - 90 * panel
        a, b, e, d = vid[panel, r, k], vid[panel, r, k + 1], vid[panel, r + 1, k + 1], vid[panel, r + 1, k]
        faces += [(a, b, e), (a, e, d)]

    # ---- the edges: every border edge of the welded grid gets a rim: over the edge (1.5 mm out along the cloth), 2.5 mm thick, and an inside facing
    edge = {}
    for a, b, e, d in q:
        for x, y in ((a, b), (b, e), (e, d), (d, a)):
            edge[(x, y)] = edge.get((x, y), 0) + 1
    border = [(x, y) for (x, y) in edge if (y, x) not in edge]
    into = np.zeros_like(flat)                               # from the border into the cloth
    for a, b, e, d in q:
        centre = (flat[a] + flat[b] + flat[e] + flat[d]) / 4
        for x in (a, b, e, d):
            into[x] += centre - flat[x]
    after = {x: y for x, y in border}
    before = {y: x for x, y in border}
    first_of = {}
    for i, s in enumerate(src):
        first_of.setdefault(s, i)
    thick = 0.22
    # (three rows: the edge's middle, the inside at the edge, the inside a facing's width in)
    rim = {}
    for x in after:
        t = flat[after[x]] - flat[before.get(x, x)]
        t /= max(np.linalg.norm(t), 1e-9)
        w = into[x] - t * np.dot(into[x], t)
        w -= normal[x] * np.dot(w, normal[x])
        w /= max(np.linalg.norm(w), 1e-9)
        base = np.array(uv_out[first_of[x]])
        n = normal[x]
        rim[x] = [add(flat[x] - w * 0.10 - n * 0.5 * thick, -w, tuple(base), x),
                  add(flat[x] - n * thick, -n, tuple(base), x),
                  add(flat[x] + w * 1.6 - n * thick, -n, tuple(base + np.array([0.0, 0.004])), x)]
    panel_of = {}
    for r, c in zip(qr, qc):
        for rr, cc in ((r, c), (r, (c + 1) % N), (r + 1, (c + 1) % N), (r + 1, c)):
            panel_of.setdefault(weld[rr, cc], []).append((0 if c < 90 else 1, rr, c, cc))
    edge_vertex = {}
    for r, c in zip(qr, qc):
        panel, k = (0, c) if c < 90 else (1, c - 90)
        cs = [vid[panel, r, k], vid[panel, r, k + 1], vid[panel, r + 1, k + 1], vid[panel, r + 1, k]]
        ws = [weld[r, c], weld[r, (c + 1) % N], weld[r + 1, (c + 1) % N], weld[r + 1, c]]
        for i in range(4):
            edge_vertex[(ws[i], ws[(i + 1) % 4])] = (cs[i], cs[(i + 1) % 4])
    for x, y in border:
        ox, oy = edge_vertex[(x, y)]
        up, vp = [ox] + rim[x], [oy] + rim[y]
        for i in range(3):
            faces += [(vp[i], up[i], up[i + 1]), (vp[i], up[i + 1], vp[i + 1])]
    outer = len(vid[vid >= 0])                                # (the vertices before the edges')
    V, F, src = np.array(pos_out), np.array(faces), np.array(src)
    T = np.array(uv_out)
    # (for the textures: how far each vertex is from the hem, from the other edges and from its panel's side, and where it is along its row and down, cm)
    lines = np.zeros((outer, 5))
    down = np.concatenate([[0], np.cumsum(g.tall[:-1])])
    hem_row = set(int(x) for x in weld[-1])
    upper = cKDTree(flat[[x for x in after if x not in hem_row]])
    for panel in range(2):
        r, k = np.where(vid[panel] >= 0)
        i = vid[panel, r, k]
        lines[i, 0] = down[-1] - down[r]
        lines[i, 1] = down[r] if g.kind == "skirt" else upper.query(V[i])[0]
        lines[i, 2] = np.minimum(k, 90 - k) * g.wide[r]
        lines[i, 3] = (k - 45) * g.wide[r]
        lines[i, 4] = down[r]

    # ---- the simulation mesh: every third column, rows about as far apart, from a little over where the cloth is free
    start = max(g.free_from - 4, g.rows_up if g.kind == "dress" else 0)
    down = np.concatenate([[0], np.cumsum(g.tall[:-1])])
    sim_rows = [start]
    for r in range(start + 1, rows):
        if down[r] - down[sim_rows[-1]] >= (2.3 if r < g.free_from + 8 else 3.0) - 0.05:
            sim_rows.append(r)
    if rows - 1 - sim_rows[-1] <= 1:
        sim_rows[-1] = rows - 1
    else:
        sim_rows.append(rows - 1)
    cols = np.arange(0, N, SIM_STEP)
    S = P[np.ix_(sim_rows, cols)]
    sid = np.arange(S.shape[0] * S.shape[1]).reshape(S.shape[:2])
    sq = np.stack([sid[:-1], np.roll(sid, -1, 1)[:-1], np.roll(sid, -1, 1)[1:], sid[1:]], 2)
    st = []
    for r in range(sq.shape[0]):
        for c in range(sq.shape[1]):
            a, b, e, d = sq[r, c]
            # (the diagonals alternate: the cloth has no grain that way)
            st += [(a, b, e), (a, e, d)] if (r + c) % 2 == 0 else [(a, b, d), (b, e, d)]
    sim_down = down[sim_rows] - down[g.free_from]
    limit = np.where(sim_down <= 0, 0.0, g.swing * smooth(sim_down / g.free_over * 0.5 + 0.0) * 2.0)
    limit = np.minimum(limit, g.swing)
    max_distance = np.repeat(limit[:, None], len(cols), 1).ravel()

    # ---- skin weights of the hanging part: the body's under each point, its helper joints' given to the joint they hang from (the cloth is not to follow a muscle),
    # smoothed over the cloth, the more the further it hangs. From the hips down the cloth before and behind a leg goes with that leg (a clip starts with the cloth in this
    # place: it must not lie inside a leg that is already forward), and what hangs between them with both
    names = ["pelvis", "spine_01", "spine_02", "spine_03", "spine_04", "spine_05", "clavicle_l", "clavicle_r", "neck_01", "thigh_l", "thigh_r"]
    joint = np.array([main_joint(n, names) for n in skin.names])
    body_w = np.zeros((len(pos), len(names)))
    np.add.at(body_w, (np.arange(len(pos))[:, None], joint[skin.bones]), skin.weights)
    not_arm = np.where(skin.arm < 0.3)[0]
    _, near = cKDTree(pos[not_arm]).query(flat, k=3)
    grid = np.zeros((rows, N, len(names)))
    grid[have] = body_w[not_arm[near]].mean(1)[ids[have]]
    known = have.astype(float)[..., None]

    def blur(sigma_rows, sigma_columns):
        mode = ("nearest", "wrap", "nearest")
        return ndimage.gaussian_filter(grid * known, (sigma_rows, sigma_columns, 0), mode=mode) / np.maximum(ndimage.gaussian_filter(known, (sigma_rows, sigma_columns, 0), mode=mode), 1e-6)
    hang = np.clip((down - down[g.free_from]) / max(down[-1] - down[g.free_from], 1.0), 0, 1)[:, None, None]
    first = smooth(hang / 0.35)
    own = blur(1.5, 2.5) * (1 - first) + blur(3.0, 6.0) * first
    z = np.where(have, P[..., 2], 0.0)
    below = smooth((marks["hip"] + 3.0 - z) / max(marks["hip"] - marks["crotch"] + 9.0, 4.0))[..., None]
    left = smooth(0.5 + np.where(have, P[..., 0], 0.0) / (2.0 * 6.5 * (marks["armpit"] / 116.4)))[..., None]
    legs = np.zeros_like(own)
    legs[..., 9:10], legs[..., 10:11] = left, 1.0 - left
    own = own * (1 - below) + legs * below
    own /= np.maximum(own.sum(-1, keepdims=True), 1e-6)
    row_down = down - down[g.free_from]
    share_of_row = smooth((row_down + 1.0) / (0.5 * g.free_over))
    row_of = np.zeros(int(ids.max()) + 1, int)
    row_of[ids[have]] = np.where(have)[0]
    share = share_of_row[row_of[src]]
    sim_share = np.repeat(share_of_row[sim_rows][:, None], len(cols), 1).ravel()
    w = own[have][np.argsort(ids[have])][src]
    sw = own[np.ix_(sim_rows, cols)].reshape(-1, len(names))

    # ---- the skin under it: 0 culled (under the fitted part, 3 rings from its edges), a value between: drawn in, 1 whole
    value = np.ones(len(pos))
    tree = cKDTree(flat)
    d, near = tree.query(pos)
    n_body = vertex_normals(pos, tris)
    # (under the cloth: within 6 cm of it, the cloth in front of the skin)
    front = np.einsum("ij,ij->i", flat[near] - pos, n_body) > -0.3
    r_near = row_of[near]
    trunk = skin.arm < 0.35
    under = front & trunk & (d < 6.0)
    at_edge = np.zeros(len(flat), bool)
    at_edge[list(after)] = True
    edge_tree = cKDTree(flat[at_edge])
    to_edge, _ = edge_tree.query(pos)
    fitted = under & (r_near <= g.free_from) & (d < 3.5)
    cull = np.where(fitted, 1.0 - smooth((to_edge - 1.2) / 1.8), 1.0)
    value = np.minimum(value, cull)
    # (the hanging part: the skin stays, a flying hem shows it, drawn in from a hand's breadth inside the hem up)
    hem_z = float(np.nanmean(P[-1, :, 2]))
    hung = trunk & (pos[:, 2] > hem_z) & (pos[:, 2] < float(np.nanmean(P[g.free_from, :, 2])) + 3.0) & ~fitted
    ramp = smooth((pos[:, 2] - hem_z - 3.0) / 10.0)
    value = np.where(hung, np.minimum(value, 1.0 - 0.72 * ramp), value)
    value = np.where(value < 0.05, 0.0, value)
    # (a UV seam's vertices are one point of the skin)
    _, one = np.unique(np.round(pos * 100).astype(np.int64), axis=0, return_inverse=True)
    most = np.zeros(one.max() + 1)
    np.maximum.at(most, one.ravel(), value)
    value = most[one.ravel()]

    return dict(garment=kind, V=V, N=np.array(nor_out), T=T, F=F, share=share, names=names, W=w, S=S.reshape(-1, 3), ST=np.array(st), limit=max_distance, sim_share=sim_share,
                SW=sw, skin=value, uv_cm=size, layout=uv, lines=lines)


def write(path, m):
    """FOwnGarmentFile: little endian; 'MWHG', version, the counts, the arrays; then (version 2) what only some garments have, as chunks of four letters, a size, that many bytes:
      NTRI  cloth folded back on itself (pleats): the first n simulation triangles give the cloth its normals, the panels one sees (m["normal_triangles"])
      SECT  the first render triangle of a second section, skinned and not cloth: shorts under a skirt (m["second"])
      VTRI  per vertex the simulation triangle of its own panel (m["own_triangle"])
      FOLD  pleats of which only the knife edges are simulated: how wide a face is by its folded-under panel, how far a fold lies in shut and open (cm; three floats, m["fold_rule"]),
            then per row and pleat its particles (five u2: its knife edge and the next, the face's start, the folded-under panel's start and end; m["folds"])
      RING  the triangles that are simulated in place of the simulation mesh's own (u2, three each; m["sim_ring"])
      COVR  an outer garment: per vertex how deep it lies in from the garment's open edges, less how far those swing open (mm; what lies under a deep one is not drawn; m["cover"])
      PIEC, PPIE  a garment of several pieces, whose cloth must not be bound to another's: per vertex its piece's bit, per particle the bits of the pieces it is of
            (m["piece"], m["sim_piece"])
    RIDE, RIDW  per vertex five triangles of particles it is drawn from, and their weights: smooth folds over a coarse simulation (palazzo.py, smooth_near; m["ride"], m["ride_weight"])"""
    extra = [(tag, np.asarray(m[key], kind).tobytes()) for tag, key, kind in ((b"NTRI", "normal_triangles", "<u4"), (b"SECT", "second", "<u4"), (b"VTRI", "own_triangle", "<u2"),
             (b"PIEC", "piece", np.uint8), (b"COVR", "cover", np.uint8), (b"PPIE", "sim_piece", np.uint8), (b"RIDE", "ride", "<u2"), (b"RIDW", "ride_weight", "<f4"), (b"RING", "sim_ring", "<u2")) if key in m]
    if "folds" in m:
        extra.append((b"FOLD", np.asarray(m["fold_rule"], "<f4").tobytes() + np.asarray(m["folds"], "<u2").tobytes()))
    def weights(w):
        order = np.argsort(-w, 1)[:, :4]
        v = np.take_along_axis(w, order, 1)
        v = v / v.sum(1, keepdims=True)
        return order.astype(np.uint8), v.astype(np.float32)
    with open(path, "wb") as f:
        names = "\n".join(m["names"]).encode()
        f.write(b"MWHG" + struct.pack("<7I", 2 if extra else 1, len(m["V"]), len(m["F"]), len(m["S"]), len(m["ST"]), len(m["skin"]), len(names)))
        f.write(names)
        for a, t in ((m["V"], "<f4"), (m["N"], "<f4"), (m["T"], "<f4"), (m["share"], "<f4"), (m["F"], "<u4")):
            f.write(np.asarray(a).astype(t).tobytes())
        i, v = weights(m["W"])
        f.write(i.tobytes() + v.astype("<f4").tobytes())
        for a, t in ((m["S"], "<f4"), (m["limit"], "<f4"), (m["sim_share"], "<f4"), (m["ST"], "<u4")):
            f.write(np.asarray(a).astype(t).tobytes())
        i, v = weights(m["SW"])
        f.write(i.tobytes() + v.astype("<f4").tobytes())
        f.write(np.asarray(m["skin"]).astype("<f4").tobytes())
        for tag, data in extra:
            f.write(tag + struct.pack("<I", len(data)) + data)


# (the skirt and the dress as they are cut since cycle 8, patterns/refine.py; MWH_OWN_CUT=c7a: the designs above, unchanged)
if os.environ.get("MWH_OWN_CUT") != "c7a":
    sys.path.insert(0, os.path.join(HERE, "patterns"))
    import refine
    refine.register(sys.modules[__name__])


def make(job):
    """One body type's garments: written, and what they measure"""
    kind, garments, layouts, weights, out, npz = job
    skin = Skin(weights)
    landmarks = Landmarks(skin)
    base = landmarks.of(load_body(REFERENCE)[0])
    pos, tris = load_body(kind)
    head = load_body(kind, "face")
    marks = landmarks.of(pos)
    scale = (marks["armpit"] - marks["knee"]) / (base["armpit"] - base["knee"])
    fields = Fields(pos, tris, skin, marks, marks["knee"] - 12.0, head)
    report, made = {}, {}
    for garment in garments:
        g = DESIGNS[garment](fields, marks, scale)
        # (a design may bring a finish of its own)
        m = getattr(g, "finish", finish)(g, (pos, tris, skin, marks), garment, layouts.get(garment))
        made[garment] = m["layout"]
        write(os.path.join(out, "%s_%s.mwhg" % (garment, kind)), m)
        if npz:
            np.savez(os.path.join(out, "%s_%s.npz" % (garment, kind)), P=g.P, body=pos, body_tris=tris, head=head[0], head_tris=head[1],
                     **{k: v for k, v in m.items() if isinstance(v, np.ndarray) or k == "uv_cm"})
        hem = float(np.nansum(np.linalg.norm(np.roll(g.P[-1], -1, 0) - g.P[-1], axis=1)))
        stretch = np.linalg.norm(np.roll(g.P[g.fit_rows:], -1, 1) - g.P[g.fit_rows:], axis=2) / g.wide[g.fit_rows:, None]
        report["%s_%s" % (garment, kind)] = dict(
            vertices=len(m["V"]), triangles=len(m["F"]), particles=len(m["S"]), free=int((m["limit"] >= 0.5).sum()), hem_cm=round(hem, 1),
            z=[round(float(m["V"][:, 2].max()), 1), round(float(m["V"][:, 2].min()), 1)], least_gap_cm=round(float(fields.solid(m["V"]).min()), 2),
            stretch=[round(float(np.nanpercentile(stretch, q)), 2) for q in (1, 50, 99)], skin_culled=int((m["skin"] <= 0.1).sum()), skin_drawn_in=int(((m["skin"] > 0.1) & (m["skin"] < 0.9)).sum()),
            marks={k: round(v, 1) for k, v in marks.items()})
    return kind, report, made


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--weights", required=True)
    p.add_argument("--out", required=True)
    p.add_argument("--types", default=",".join(TYPES))
    p.add_argument("--garments", default=",".join(DESIGNS))
    p.add_argument("--npz", action="store_true", help="the arrays too, for own_garments_view.py and own_garments_textures.py")
    p.add_argument("--jobs", type=int, default=6)
    a = p.parse_args()
    os.makedirs(a.out, exist_ok=True)
    garments = a.garments.split(",")
    # (the reference body first: its pattern layout is every body's, for one set of textures)
    _, report, layouts = make((REFERENCE, garments, {}, a.weights, a.out, a.npz))
    others = [(kind, garments, layouts, a.weights, a.out, a.npz) for kind in a.types.split(",") if kind != REFERENCE]
    with multiprocessing.Pool(max(min(a.jobs, len(others)), 1)) as pool:
        for kind, more, _ in pool.imap(make, others):
            report.update(more)
            print(kind, flush=True)
    json.dump(report, open(os.path.join(a.out, "report.json"), "w"), indent=1)
    for name, r in report.items():
        print(name, "hem", r["hem_cm"], "z", r["z"], "gap", r["least_gap_cm"], "stretch", r["stretch"], "particles", r["particles"], r["free"], "skin", r["skin_culled"], r["skin_drawn_in"])


if __name__ == "__main__":
    main()
