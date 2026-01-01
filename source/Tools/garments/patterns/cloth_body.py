"""What a hanging garment's cloth meets in the game: the trunk's and the legs' capsules as UMwhSecondaryComponent::FitClothBody lays them through the skin, for a body type.

They stand up to 3.5 cm outside the skin (circles round a thigh that is none, and the cloth's thickness). A garment draped over the skin alone has the valleys of its folds inside them:
the game pushes each one out, and at rest the folds begin with a dent at the hip. A design drapes over field(): the skin and the capsules in one."""
import os

import numpy as np
from numba import njit
from scipy.interpolate import RegularGridInterpolator
from scipy.spatial import cKDTree

THICKNESS = 1.0          # the game's cloth off its colliders (ClothThickness)
SORTS = ("pelvis", "spine_01", "spine_02", "spine_03", "spine_04", "thigh_l", "calf_l", "thigh_r", "calf_r", "clavicle_l", "clavicle_r", "neck_01")


def _joints(prefix, pos):
    """Where the joints lie in a type's body: the dump's own, moved as the skin round them differs (an affine fit of the nearest 160 vertices)"""
    rows = [line.split() for line in open(prefix + "_bodybones.txt")]
    names, parents = [r[1] for r in rows], [int(r[2]) for r in rows]
    place = np.fromfile(prefix + "_bodyref.bin", np.float32).reshape(-1, 4, 4)[:, 3, :3].astype(float)
    body = np.fromfile(prefix + "_body.bin", np.float32).reshape(-1, 3).astype(float)
    tree, at = cKDTree(body), {}
    for name in SORTS + ("foot_l", "foot_r"):
        p = place[names.index(name)]
        near = tree.query(p, k=160)[1]
        a = np.concatenate([body[near] - p, np.full((160, 1), 10.0)], 1)
        at[name] = 10.0 * np.linalg.lstsq(a, pos[near], rcond=None)[0][3]
    return names, parents, at


def inside_skin(points, m, r, outward, turns=4):
    """A leg's circle (middle m, radius r, in the plane across the bone) moved in until it stands out of the skin's outline (points) in no direction of its outer half: two circles in
    the corners of the box round the skin stood out of the hip at an angle, up to 3 cm"""
    way = np.radians(np.arange(-90.0, 91.0, 15.0))
    ways = np.stack([outward * np.cos(way), np.sin(way)], 1)
    along = np.sort(points @ ways.T, axis=0)
    reach = along[len(points) - 1 - len(points) // 40]
    m = m.copy()
    for _ in range(turns):
        over = ways @ m + r - reach
        k = int(over.argmax())
        if over[k] <= 0.02:
            break
        m -= ways[k] * over[k]
    return m


def capsules(prefix, pos, skin, round_hips=0):
    """[(place, radius)] and the pairs of them that are a capsule: (a, b, leg: -1 the trunk's, 0 the left one's, 1 the right one's). round_hips: the garment's HipRound, how many of
    the thigh's stations, from the uppermost, have their circles inside the skin's outline"""
    names, parents, joint = _joints(prefix, pos)
    sort = np.full(len(names), -1)
    for b in range(len(names)):
        w = b
        while w >= 0 and sort[b] < 0:
            sort[b] = SORTS.index(names[w]) if names[w] in SORTS else -1
            w = parents[w]
    share = np.zeros((len(pos), len(SORTS)))
    s = sort[skin.bones]
    for k in range(s.shape[1]):
        ok = np.where(s[:, k] >= 0)[0]
        np.add.at(share, (ok, s[ok, k]), skin.weights[ok, k])
    arm = (share[:, 9:11].sum(1) > 0) & (pos[:, 2] < joint["spine_04"][2] - 10.0)
    most = share[:, :9].argmax(1)
    use = (np.abs(pos[:, 0]) <= 30.0) & ~arm & (share[np.arange(len(pos)), most] > 0.25)
    of = [pos[use & (most == k)] for k in range(9)]
    spheres, links = [], []

    def extent(v):
        if len(v) < 8:
            return None
        v, n = np.sort(v), len(v) // 40
        return v[n], v[len(v) - 1 - n]

    def add(p, r):
        spheres.append((p, r))
        return len(spheres) - 1

    # the trunk: seven levels, three spheres side by side
    low, high = joint["thigh_l"][2] - 6.0, joint["spine_04"][2]
    step, before = (high - low) / 6.0, [None] * 3
    for level in range(7):
        z = low + step * level
        slab = np.concatenate([of[t][np.abs(of[t][:, 2] - z) < 0.5 * step] for t in (0, 1, 2, 3, 4, 5, 7)])
        w = extent(slab[:, 0])
        if w is None:
            continue
        mid, half = 0.5 * (w[0] + w[1]), 0.5 * (w[1] - w[0])
        x = (slab[:, 0] - mid) / half
        for col in range(3):
            side, now = col - 1, None
            d = extent(slab[(np.abs(x) < 0.2) if col == 1 else ((x * side > 0.2) & (x * side < 0.7)), 1])
            if d is not None:
                r = float(np.clip(0.5 * (d[1] - d[0]), 1.0, 30.0 if col == 1 else 0.8 * half))
                now = add(np.array([mid if col == 1 else mid + side * (half - r), 0.5 * (d[0] + d[1]), z]), r)
                if before[col] is not None:
                    links.append((before[col], now, -1))
            before[col] = now
    # the legs: stations along each bone, the thigh's from above its joint; two circles one before the other at each
    for side in range(2):
        for segment in range(2):
            k = 5 + 2 * side + segment
            a = joint[SORTS[k]]
            axis = joint[SORTS[k + 1] if segment == 0 else "foot_" + "lr"[side]] - a
            across = np.cross(axis, [0.0, 1.0, 0.0])
            across /= np.linalg.norm(across)
            ahead = np.cross(across, axis)
            ahead /= np.linalg.norm(ahead)
            d, before = of[k] - a, [None, None]
            for station in range(-1 if segment == 0 else 0, 5):
                at = 0.25 * station * (0.7 if station < 0 else 1.0)
                p = d[np.abs(d @ axis / (axis @ axis) - at) < 0.125]
                w, e = extent(p @ across), extent(p @ ahead)
                if w is None or e is None:
                    before = [None, None]
                    continue
                mid, half = np.array([0.5 * (w[0] + w[1]), 0.5 * (e[0] + e[1])]), np.array([0.5 * (w[1] - w[0]), 0.5 * (e[1] - e[0])])
                r = max(min(half), 1.0) * (1.18 if segment == 0 and station == 4 else 1.0)
                apart = np.maximum(half - r, 0.0)
                one, now = np.linalg.norm(apart) < 0.5, []
                for circle in range(2):
                    if one and circle == 1:
                        now.append(now[0])
                        continue
                    m = mid + (0.0 if one else apart if circle == 0 else -apart)
                    if segment == 0 and station + 1 < round_hips:
                        m = inside_skin(np.stack([p @ across, p @ ahead], 1), m, r, np.sign((a @ np.array([1.0, 0, 0])) * across[0]))
                    now.append(add(a + axis * at + across * m[0] + ahead * m[1], r))
                for circle in range(2):
                    if before[circle] is not None and (before[circle], now[circle], side) not in links:
                        links.append((before[circle], now[circle], side))
                before = now
    return spheres, links


def thinned(place, radius, links, barely, seat=0.0):
    """The radii as FitClothBody's last step leaves them: thinner where cloth that may hardly leave its place (barely) lies inside a sphere, the trunk's by at most 2 cm, those of the
    thighs' first three stations by at most seat, the rest of the legs not at all"""
    legs = [l for l in links if l[2] >= 0]
    ends = {l[1] for l in legs}
    upper = {l[0] for l in legs if l[0] not in ends}
    for _ in range(2):
        upper |= {l[1] for l in legs if l[0] in upper}
    most = np.zeros(len(radius))
    for a, b, leg in links:
        for s in (a, b):
            most[s] = 2.0 if leg < 0 else seat if s in upper else 0.0
    less = np.zeros(len(radius))
    for a, b, leg in links:
        if most[a] > 0 or most[b] > 0:
            ab = place[b] - place[a]
            t = np.clip((barely - place[a]) @ ab / max(ab @ ab, 1e-4), 0.0, 1.0)
            deep = radius[a] + (radius[b] - radius[a]) * t + THICKNESS + 0.1 - np.linalg.norm(barely - place[a] - t[:, None] * ab, axis=1)
            less[a] = max(less[a], np.minimum(deep[t < 1], most[a]).max(initial=0.0))
            less[b] = max(less[b], np.minimum(deep[t > 0], most[b]).max(initial=0.0))
    return np.maximum(radius - less, 1.0)


@njit(cache=True)
def _distance(x, y, z, a, b, ra, rb, reach):
    out = np.full((len(x), len(y), len(z)), reach)
    for c in range(len(a)):
        most = max(ra[c], rb[c]) + reach
        d0, d1, d2 = b[c, 0] - a[c, 0], b[c, 1] - a[c, 1], b[c, 2] - a[c, 2]
        dd = max(d0 * d0 + d1 * d1 + d2 * d2, 1e-6)
        for k in range(len(z)):
            if z[k] < min(a[c, 2], b[c, 2]) - most or z[k] > max(a[c, 2], b[c, 2]) + most:
                continue
            for i in range(len(x)):
                for j in range(len(y)):
                    p0, p1, p2 = x[i] - a[c, 0], y[j] - a[c, 1], z[k] - a[c, 2]
                    t = min(max((p0 * d0 + p1 * d1 + p2 * d2) / dd, 0.0), 1.0)
                    p0 -= t * d0
                    p1 -= t * d1
                    p2 -= t * d2
                    d = np.sqrt(p0 * p0 + p1 * p1 + p2 * p2) - (ra[c] + (rb[c] - ra[c]) * t)
                    if d < out[i, j, k]:
                        out[i, j, k] = d
    return out


def field(fields, z_free, over, level=0.7, spare=0.15, barely=None, seat=0.0, round_hips=0):
    """fields.solid and the capsules in one distance field: cloth that lies at level of it is spare cm clear of what holds it off in the game. The capsules come in over the first
    over cm under z_free (there the cloth may hardly leave its fitted place). barely: points of the cloth just under z_free as it is fitted: the game makes the trunk's spheres up to 2 cm
    thinner where such cloth lies inside them, the thighs' upper quarter up to seat cm (the garment's SeatThinner). round_hips: its HipRound"""
    spheres, links = capsules(fields.skin.prefix, fields.pos[:fields.body_count], fields.skin, round_hips)
    place, radius = np.array([s[0] for s in spheres]), np.array([s[1] for s in spheres])
    a, b = np.array([l[0] for l in links]), np.array([l[1] for l in links])
    if barely is not None:
        radius = thinned(place, radius, links, barely, seat)
    d = _distance(fields.x, fields.y, fields.z, place[a], place[b], radius[a], radius[b], 12.0)
    t = np.clip((z_free - fields.z) / over, 0.0, 1.0)
    d += level - spare - THICKNESS + 4.0 * (1.0 - t * t * (3.0 - 2.0 * t))
    d[:, :, fields.z > z_free] = 20.0
    values = np.minimum(fields.solid.values, d)
    return RegularGridInterpolator((fields.x, fields.y, fields.z), values, bounds_error=False, fill_value=20.0)


def keep_out(field, p, level):
    """The points out of the field to level"""
    p = p.copy()
    for _ in range(6):
        d = field(p)
        bad = d < level
        if not bad.any():
            break
        q, g = p[bad], np.zeros((int(bad.sum()), 3))
        for k in range(3):
            e = np.zeros(3)
            e[k] = 0.4
            g[:, k] = field(q + e) - field(q - e)
        p[bad] = q + (level - d[bad] + 0.02)[:, None] * g / np.maximum(np.linalg.norm(g, axis=1, keepdims=True), 1e-6)
    return p
