"""The Flared Skirt and the Swing Dress as they are cut since cycle 8: our own designs, made here. own_garments.py registers this module's cuts and finish for
the two (MWH_OWN_CUT=c7a in the environment bakes the first cuts); its bodies, fields, drape, file format and command line are used as they are.

What a tailor would do that the first cuts did not:
  dress   shoulder princess seams that shape it over the bust and in to the waist and open into the flare from there to the hem, side seams, a centre back seam
          with a concealed zip, a scooped neck drawn as one curve, armholes that end right under the arm, straps a hand's three fingers wide; the bodice is a
          taut membrane over the body whose edges lie on the skin (loose from the bust on, as it was first cut, its cloth was pushed together at the waist in the Run)
  skirt   six gores: side seams, a seam over each hip bone and behind, a centre back seam with a zip; a waistband of its own thickness with a buttoned tab; free from under it
  both    draped over what the game's cloth meets (cloth_body.py), not over the skin alone: their folds hang at rest as they were laid
          neck, armholes and waist finished with tape geometry (a folded binding, at the waistband a facing inside), hems turned up
The seams, the tape and the hems take their texture from a trim sheet: strips that repeat every TILE cm along them, eight times as fine as the panels
(refine_textures.py draws it, STRIPS is their common layout).

  python own_garments.py ...                    bakes them (its header)
  python patterns/refine_textures.py <folder> <out>
  python patterns/refine_view.py <folder> <textures> <out.jpg> SwingDress_f_med_nrw ...      a textured preview"""
import numpy as np
from numba import njit
from scipy import ndimage
from scipy.interpolate import PchipInterpolator
from scipy.spatial import cKDTree

import cloth_body

og = None       # own_garments, as it runs (register)

# ---------------------------------------------------------------------------------------------------------------------
# The trim sheet: the texture's first rows. Per strip its first pixel row, its height in cm and its pixels per cm across; along it TILE cm are the width

SHEET = 2048
TILE = 16.0
GUTTER = 14
SEAM = 0.60          # half a seam strip (cm)
WAIST_WIDE = (86.0, 99.0)  # the dress' waist ring (cm on the reference's height) from which on its flare gets narrower, and where it is narrowest
FRONT_FLARE = 0.7          # the share of the flare the dress' front panel has against the others
TAPE = 0.72          # the binding's width outside
HEM = 1.9            # the hem's
BAND = 3.6           # the waistband's (times the body's scale: its texture stretches with it)
ARMHOLE_UP = 0.8     # the dress' ring at the armholes over the armpit (times the scale; their lowest place is 2.2 under it)
SIM_COLUMN, SIM_ROWS = 3, (2.9, 4.4)      # a particle every third column (two: at rest the cloth crumples into folds as narrow as they), and the rows' distance (cm), the first ones' and the rest's
WAIST_SEAM = 0.32    # half the strip (cm) of the seam that joins the dress' bodice and skirt, where the cloth goes free (0: none, the panels in one piece from shoulder to hem, a ledge without a reason on a wide waist)
FRONT_BARE = dict(dress=4.0, skirt=11.0)      # from how far over the hem on the thighs' front stop being drawn (cm; squatting, the dress let them out up to 16 cm over its hem while it was 11)
HIP_ROUND = 3        # own_garments.json's drape setting of the same name: the thighs' colliders at the hips inside the skin's outline (cloth_body.inside_skin)
WAIST_IN = 0.36      # how much the bodice goes in per cm from the bust to the waist, at most


def strips(*wanted):
    out, at = {}, GUTTER
    for name, cm, px in wanted:
        out[name] = (at, cm, px)
        at += int(round(cm * px)) + GUTTER
    return out, at


STRIPS, ROWS = strips(("seam", 2 * SEAM, 64), ("tape", 1.70, 64), ("hem", 3.7, 56), ("facing", 3.4, 28), ("band", 4.0, 56), ("parts", 2.2, 64))


def strip_v(name, cm):
    first, _, px = STRIPS[name]
    return (first + np.asarray(cm, float) * px) / SHEET


# ---------------------------------------------------------------------------------------------------------------------
# The cuts

class Trunk:
    """The skin the edges lie on: the body without its arms, and the neck"""

    def __init__(self, fields, skin, body_count):
        keep = np.ones(len(fields.pos), bool)
        keep[:body_count] = skin.arm < 0.45
        self.pos, self.normals = fields.pos[keep], fields.normals[keep]
        self.tree = cKDTree(self.pos)

    def height(self, p):
        """How far each point is off the skin, and the skin's direction there"""
        d, i = self.tree.query(p, k=10)
        w = 1.0 / (d + 0.25) ** 2
        w /= w.sum(1, keepdims=True)
        n = (self.normals[i] * w[..., None]).sum(1)
        n /= np.maximum(np.linalg.norm(n, axis=1, keepdims=True), 1e-9)
        return np.einsum("ij,ij->i", p - (self.pos[i] * w[..., None]).sum(1), n), n

    def between(self, p, least, most, turns=2):
        p = p.copy()
        for _ in range(turns):
            h, n = self.height(p)
            move = np.where((h < least) & (h > -5.0), least - h, np.where(h > most, most - h, 0.0))
            p += move[:, None] * n
        return p


def neck_root(trunk):
    """How far from the middle (cm) the neck has become the shoulder: its upper line falls less than 7 in 10 from there"""
    p, xs = trunk.pos, np.arange(5.0, 15.0, 0.5)
    # (Trunk's neck ends 8 cm over the body's mesh: a slice that still reaches there is neck)
    cap = p[:, 2].max()
    line = np.array([p[np.abs(np.abs(p[:, 0]) - x) < 0.5, 2].max() for x in xs])
    for i in range(len(xs) - 2):
        if line[i] < cap - 3.0 and line[i] - line[i + 2] < 0.7:
            return float(xs[i])
    return 7.5


def edge_distance(P, there, border):
    """Per point of the grid its way (cm, straight) to the nearest border point"""
    out = np.full(there.shape, 99.0)
    out[there] = cKDTree(P[border]).query(P[there])[0]
    return out


def settled(P, first_row):
    """The draped rows without lumps smaller than a hand's width of cloth could hold (the solver's, a knuckle of the body field's), the fold's own waves kept"""
    soft = ndimage.gaussian_filter(P[first_row:], (1.3, 1.3, 0), mode=("nearest", "wrap", "nearest"))
    keep = og.smooth(np.arange(len(soft)) / 4.0)[:, None, None]
    P[first_row:] = P[first_row:] * (1 - keep) + soft * keep


def panel_links(ids, wide, tall, more):
    """og.grid_links for a pattern whose columns are not all as wide: more (rows x columns) is what an edge along the ring has over the row's wide"""
    links = og.grid_links(ids, wide, tall)
    row, col = np.full(ids.max() + 1, -1), np.full(ids.max() + 1, -1)
    r, c = np.nonzero(ids >= 0)
    row[ids[r, c]], col[ids[r, c]] = r, c
    a, b, rest = links[0], links[1], np.array(links[2], float)
    same = row[a] == row[b]
    run = np.concatenate([np.zeros((len(more), 1)), np.cumsum(np.concatenate([more, more], 1), 1)], 1)
    step = (col[b] - col[a]) % ids.shape[1]
    rest[same] += ((run[row[a], col[a] + step] - run[row[a], col[a]]) * np.where(step > 1, 0.985, 1.0))[same]
    links[2] = rest
    return links


def swing_dress(fields, marks, scale):
    """Straps, a scooped neck, a bodice shaped to the waist and a flare from there, to a hand over the knee"""
    N = og.N
    ease = 0.8
    z0 = marks["armpit"] + ARMHOLE_UP * scale
    z_hem = marks["knee"] + 10.0 * scale
    a = 2.0 * np.pi * np.arange(N) / N
    mid = fields.ring(z0, 3.0, 0.0)
    centre = 3.0 + 0.5 * (mid[45] - mid[135])
    fit = np.linspace(z0, marks["waist"] + 1.0 * scale, 16)
    rings = np.array([fields.ring(z, centre, ease + 0.35 * scale * og.smooth((z0 - z - 8.0 * scale) / (z0 - fit[-1] - 8.0 * scale))) for z in fit])
    # (from the fullest place a straight line in to the waist, as steep as the seams can shape it; never in under a bust or a belly)
    for r in range(1, len(rings)):
        rings[r] = np.maximum(rings[r], rings[r - 1] - WAIST_IN * (fit[r - 1] - fit[r]))
    rings = ndimage.gaussian_filter(rings, (1.2, 2.5), mode=("nearest", "wrap"))
    top = np.stack([rings * np.cos(a), centre + rings * np.sin(a), np.repeat(fit[:, None], N, 1)], 2)
    length = (fit[-1] - z_hem) * 1.02
    # (over a belly the cloth hangs free before the thighs: as wide as on the others it gathered in one deep fold there, whose walls passed through each other when the wearer stood)
    slope = float(np.interp(og.ring_lengths(top[-1]) * N / scale, WAIST_WIDE, (2.6, 1.8)))
    count = 38
    hung = cloth_body.field(fields, float(fit[-1]), 5.0 * scale, round_hips=HIP_ROUND)
    low, _ = og.flare_rows(hung, ease, centre, fit[-1], rings[-1], length, slope, count, 23, (7, 8, 9))
    lower = np.concatenate([top, low])
    first, last, seam = 12, 32, 25                           # the strap's columns, armhole to neck, and the princess seam's (of the front's 0..45 half)
    aside = np.minimum(np.arange(N) % 90, 90 - np.arange(N) % 90)
    dip = 2.2 * scale * np.sqrt(np.clip(1.0 - (aside / float(first + 1)) ** 2, 0, 1))
    fade = 1.0 - og.smooth(np.arange(len(lower)) / 9.0)
    lower[:, :, 2] -= fade[:, None] * dip[None]

    # the body's profile over the shoulder in the plane of each x: per half, by the share of the way from the ring's height up to the crest
    crest_neck = float(np.clip(neck_root(fields.trunk) + 1.0, 8.5 * scale, 11.5 * scale))
    crest_arm = max(12.7 * scale, crest_neck + 4.2 * scale)
    front_rows, strap_rows = 10, 12
    xs = np.arange(0.0, 26.0, 0.5)
    alpha = np.linspace(0.0, np.pi, 121)
    r = np.arange(1.0, 40.0, 0.25)
    halves, lengths = np.zeros((2, len(xs), 61, 3)), np.zeros((2, len(xs)))
    profile = np.zeros((len(xs), len(alpha), 3))
    for i, x in enumerate(xs):
        q = np.stack([np.full((len(alpha), len(r)), x), centre + np.outer(np.cos(alpha), r), z0 + np.outer(np.sin(alpha), r)], 2)
        v = fields.hull(q.reshape(-1, 3)).reshape(len(alpha), len(r))
        for k in range(len(alpha)):
            below = np.where(v[k] < 0.5)[0]
            j = min(below[-1], len(r) - 2) if len(below) else 0
            t = np.clip((0.5 - v[k, j]) / max(v[k, j + 1] - v[k, j], 1e-6), 0, 1)
            profile[i, k] = (x, centre + np.cos(alpha[k]) * (r[j] + 0.25 * t), z0 + np.sin(alpha[k]) * (r[j] + 0.25 * t))
    profile = ndimage.gaussian_filter(profile, (1.5, 2.0, 0), mode="nearest")
    for i in range(len(xs)):
        crest = int(np.argmax(profile[i, :, 2]))
        for h, line in enumerate((profile[i, :crest + 1], profile[i, crest:][::-1])):
            d = np.concatenate([[0], np.cumsum(np.linalg.norm(np.diff(line, axis=0), axis=1))]) if len(line) > 1 else np.zeros(1)
            lengths[h, i] = d[-1]
            for c in range(3):
                halves[h, i, :, c] = np.interp(np.linspace(0, d[-1], 61), d, line[:, c])

    def at(half, x, f):
        # (a slice through the neck has another length than one through the shoulder: a neckline drawn by shares had a corner there. Inside the strap the strap's counts)
        reach = np.interp(max(abs(x), crest_neck), xs, lengths[half]) / max(np.interp(abs(x), xs, lengths[half]), 1.0)
        u, w = np.clip(abs(x) / 0.5, 0, len(xs) - 1.001), np.clip(f * reach, 0, 1) * 60 * 0.9999
        i, k = int(u), int(w)
        fu, fw = u - i, w - k
        H = halves[half]
        p = (H[i, k] * (1 - fu) + H[i + 1, k] * fu) * (1 - fw) + (H[i, k + 1] * (1 - fu) + H[i + 1, k + 1] * fu) * fw
        return np.array([x, p[1], p[2]])

    # the yoke: two border curves (the armhole's and the neck's, by the share of the way up), what lies between them blended
    rows_up = front_rows + strap_rows
    yoke = np.full((2, rows_up + 1, N, 3), np.nan)
    neck_depth = (0.50, 0.74)                                # how far up the neckline is in the middle, before and behind
    share_of = PchipInterpolator([first, seam, last], [0.0, 0.5, 1.0])
    middle_columns = 45 - last
    for half in range(2):
        way = np.linalg.norm(np.diff(halves[half, 16], axis=0), axis=1).sum()      # (cm from the ring to the crest at the neck's side)
        turn = np.linspace(0, np.pi / 2, 200)
        nx, nf = crest_neck * np.sin(turn) ** 0.92, neck_depth[half] + (1 - neck_depth[half]) * (1 - np.cos(turn)) ** 1.05
        run = np.concatenate([[0], np.cumsum(np.hypot(np.diff(nx), np.diff(nf) * way))]) / 1.0
        # (its places: along the bottom to the strap's inner column, then up the strap)
        turned = run[-1] * middle_columns / (middle_columns + strap_rows * 1.0)
        neck = lambda s: (np.interp(s, run, nx), np.interp(s, run, nf))
        for j in range(first, 91 - first):
            col = j if half == 0 else (N - j) % N
            side = 1.0 if j < 45 else -1.0
            m = min(j, 90 - j)
            base = lower[0, col]
            foot, foot_arm = abs(base[0]), abs(lower[0, first if half == 0 else N - first][0])
            foot_neck = abs(lower[0, last if half == 0 else N - last][0])
            arm_f = lambda k: 0.56 * k / front_rows if k <= front_rows else 0.56 + 0.44 * (k - front_rows) / strap_rows
            # (up beside the arm first, then in to the strap)
            arm_x = lambda f: foot_arm + (crest_arm - foot_arm) * (1.0 - (1.0 - min(f / 0.85, 1.0)) ** 1.6) - 0.15 * scale * np.sin(np.pi * min(f, 1.0))
            s = float(share_of(m)) if m <= last else 1.0
            for k in range(rows_up + 1):
                if k > front_rows and m > last:
                    continue
                if m <= last:
                    corner_x, corner_f = neck(turned)
                    if k <= front_rows:
                        t = k / float(front_rows)
                        f = t * (arm_f(front_rows) * (1 - s) + corner_f * s)
                        x = foot + (1 - s) * (arm_x(arm_f(k)) - foot_arm) + s * (corner_x - foot_neck) * t ** 0.9
                        # (what the ring's columns are off the straight line between the two borders goes with the way up)
                        x -= (foot - ((1 - s) * foot_arm + s * foot_neck)) * t ** 1.5
                    else:
                        x1, f1 = neck(turned + (run[-1] - turned) * (k - front_rows) / strap_rows)
                        f0 = arm_f(k)
                        x, f = arm_x(f0) * (1 - s) + x1 * s, f0 * (1 - s) + f1 * s
                else:
                    x1, f1 = neck(turned * (45 - m) / float(middle_columns))
                    t = k / float(front_rows)
                    x, f = foot + (x1 - foot) * t, f1 * t
                p = at(half, x, f)
                p[0] = side * x
                q = og.smooth(k / 3.0)
                yoke[half, k, col] = base * (1 - q) + p * q if k < 3 else p
    up = np.full((rows_up, N, 3), np.nan)
    for half in range(2):
        for k in range(1, rows_up + 1):
            row = rows_up - k
            m = ~np.isnan(yoke[half, k, :, 0])
            up[row, m] = yoke[half, k, m]
    across = (N - np.arange(N)) % N                          # (the column behind the shoulder seam)
    straps = [j for j in list(range(first, last + 1)) + list(range(90 - last, 91 - first))]
    for j in straps:
        up[0, j] = up[0, across[j]] = 0.5 * (up[0, j] + up[0, across[j]])
    P = np.concatenate([up, lower])

    # taut: every point goes to the middle of its neighbours (more along the ring than down: the cloth spans from one support to the next), the skin holds it up;
    # the edges lie on the skin and the cloth leaves it slowly from there
    trunk = fields.trunk

    def skin_ways(Q, ok):
        """The way off the skin under each point of the grid, evened out over the cloth (a crease of flesh turns it from point to point)"""
        n = np.zeros_like(Q)
        n[ok] = trunk.height(Q[ok])[1]
        for _ in range(6):
            total = n + np.roll(n, 1, 1) + np.roll(n, -1, 1) + np.concatenate([n[1][across][None], n[:-1]]) + np.concatenate([n[1:], n[-1:]])
            n = np.where(ok[..., None], total, 0.0)
            n /= np.maximum(np.linalg.norm(n, axis=2, keepdims=True), 1e-9)
        return n

    def iron(zone, turns, across_share, still_rows, fade=0):
        Q = P[:zone].copy()
        ok = ~np.isnan(Q[:, :, 0])
        over = np.concatenate([ok[1][across][None] & ok[:1], ok[:-1]])
        left, right = np.roll(ok, 1, 1), np.roll(ok, -1, 1)
        inside = ok & left & right & over & np.roll(over, 1, 1) & np.roll(over, -1, 1)
        inside[:-1] &= np.roll(ok, 1, 1)[1:] & np.roll(ok, -1, 1)[1:]
        edge = ok & ~inside
        edge[-1] = False
        still = edge.copy()
        still[still_rows] = True
        for turn in range(turns):
            gone = np.full((1, N, 3), np.nan)
            down_mean = 0.5 * (np.concatenate([gone, Q[:-1]]) + np.concatenate([Q[1:], gone]))
            down_mean[0] = 0.5 * (Q[1][across] + Q[1])
            mean = (1.0 - across_share) * down_mean + across_share * 0.5 * (np.roll(Q, 1, 1) + np.roll(Q, -1, 1))
            go = ok & ~still & ~np.isnan(mean[:, :, 0])
            # (off the skin and toward it only, hardly along it: averaged places would fold the grid at the armhole's inward corner)
            if turn % 10 == 0:
                away_from_skin = skin_ways(Q, ok)
            out = away_from_skin[go]
            step = 0.8 * (mean[go] - Q[go])
            Q[go] += 0.03 * step + 0.97 * (step * out).sum(1, keepdims=True) * out
            for j in straps:
                Q[0, j] = Q[0, across[j]] = 0.5 * (Q[0, j] + Q[0, across[j]])
            if turn % 4 == 3 or turn > turns - 8:
                if turn % 20 == 3:
                    away = edge_distance(Q, ok, edge)
                free = ok & ~still
                # (from the edge's own height: a step beside it folds the cloth over it where the shoulder slopes)
                least = 0.33 + 0.54 * og.smooth(away[free] / 5.0)
                push = trunk.between(Q[free], least, least + 0.02 + 0.28 * away[free] + 0.06 * away[free] ** 2, 1) - Q[free]
                # (off the skin the same way, for the same reason)
                out = away_from_skin[free]
                along, size = (push * out).sum(1), np.linalg.norm(push, axis=1)
                Q[free] += out * (np.sign(along) * np.minimum(size ** 2 / np.maximum(np.abs(along), 1e-9), 1.6 * size))[:, None]
        if fade:
            # (less and less over its last rows)
            keep = og.smooth((zone - 1 - np.arange(zone)) / float(fade))[:, None, None]
            Q = P[:zone] * (1 - keep) + Q * keep
        P[:zone] = Q
    # (each opening one flowing curve: its corners in the grid are rounded off, and the cloth beside goes with its edge, the less the farther it is)
    drawn = P[:rows_up + 9].copy()
    front_edge = [(r, first) for r in range(rows_up + 1)]
    left_arm = front_edge + [(rows_up, c % N) for c in range(first - 1, -first, -1)] + [(r, N - first) for r in range(rows_up, 0, -1)]
    right_arm = [(r, (90 - c) % N) for r, c in left_arm]
    neck_front = [(r, last) for r in range(rows_up - front_rows + 1)] + [(rows_up - front_rows, c) for c in range(last + 1, 91 - last)] + [(r, 90 - last) for r in range(rows_up - front_rows - 1, 0, -1)]
    neck_whole = neck_front + [(0, 90 - last)] + [(r, across[c]) for r, c in neck_front[::-1]][:-1]
    for loop, soft in ((left_arm, 2.6 * scale), (right_arm, 2.6 * scale), (neck_whole, 1.1 * scale)):
        rc = np.array(loop)
        line = trunk.between(P[rc[:, 0], rc[:, 1]], 0.32, 0.36, 4)
        d = np.concatenate([[0], np.cumsum(np.linalg.norm(np.roll(line, -1, 0) - line, axis=1))])
        even = np.linspace(0, d[-1], 601)[:-1]
        curve = np.stack([np.interp(even, d, np.append(line[:, k], line[0, k])) for k in range(3)], 1)
        curve = ndimage.gaussian_filter1d(curve, soft / (even[1] - even[0]), axis=0, mode="wrap")
        line = np.stack([np.interp(d[:-1], np.append(even, d[-1]), np.append(curve[:, k], curve[0, k])) for k in range(3)], 1)
        line = trunk.between(line, 0.32, 0.36, 4)
        # (flowing over a fold of flesh, not into it)
        step = max((d[-1] / len(line)), 0.2)
        line = ndimage.gaussian_filter1d(line, 1.1 * scale / step, axis=0, mode="wrap")
        P[rc[:, 0], rc[:, 1]] = trunk.between(line, 0.25, 0.75, 2)
    P[0, across[straps]] = P[0, straps]
    held_edge = np.zeros(drawn.shape[:2], bool)
    for loop in (left_arm, right_arm, neck_whole):
        held_edge[tuple(np.array(loop).T)] = True
    held_edge[0, across[straps]] |= held_edge[0, straps]
    shift = np.where(held_edge[..., None], P[:rows_up + 9] - drawn, 0.0)
    known = ~np.isnan(drawn[:, :, 0])
    fixed = held_edge | ~known
    fixed[-1] = True
    for _ in range(300):
        total, beside = np.zeros_like(shift), np.zeros(known.shape)
        above, over = np.concatenate([shift[1][across][None], shift[:-1]]), np.concatenate([known[1][across][None], known[:-1]])
        for value, there in ((np.roll(shift, 1, 1), np.roll(known, 1, 1)), (np.roll(shift, -1, 1), np.roll(known, -1, 1)), (above, over), (np.concatenate([shift[1:], shift[-1:]]), np.concatenate([known[1:], known[-1:]]))):
            total += np.where(there[..., None], value, 0.0)
            beside += there
        shift = np.where(fixed[..., None], shift, total / np.maximum(beside, 1.0)[..., None])
    P[:rows_up + 9] = drawn + shift
    bodice = rows_up + len(top) - 2
    iron(bodice, 200, 0.72, slice(bodice - 1, None))
    def flat_beside_armhole(columns=4):
        """The cloth under the armhole's tape is straight from its edge to the fourth column in (about the tape's width; it bridges a crease of flesh there)"""
        for edge_column, way in ((first, 1), (N - first, -1), (90 - first, -1), (90 + first, 1)):
            a, b = P[:rows_up, edge_column], P[:rows_up, edge_column + way * columns]
            for j in range(1, columns):
                line = a + (b - a) * j / columns
                P[:rows_up, edge_column + way * j] = trunk.between(line, 0.20, 99.0, 1)
    flat_beside_armhole()

    ids = np.where(np.isnan(P[:, :, 0]), -1, 0)
    ids[ids == 0] = np.arange(int((ids == 0).sum()))
    there = ids >= 0
    fit_rows = rows_up + len(top)
    held = np.zeros(P.shape[:2], bool)
    held[:fit_rows - 3] = True
    tall = np.array([np.nanmean(np.linalg.norm(P[r + 1] - P[r], axis=1)) for r in range(len(P) - 1)] + [0.0])
    wide = np.array([np.nanmean(np.linalg.norm(np.roll(P[r], -1, 0) - P[r], axis=1)) for r in range(fit_rows)]
                    + list(og.flare_widths(og.ring_lengths(P[fit_rows - 1]), slope, length, count, 9.0)))
    # (nowhere narrower than the body it hangs over, and as wide from there down)
    for r in range(fit_rows, len(P)):
        if P[r, 0, 2] > marks["crotch"]:
            q = np.maximum(fields.ring(float(P[r, 0, 2]), centre, 1.6 * scale), fields.ring(float(P[r, 0, 2]), centre, 0.9, hung))
            wide[r:] = np.maximum(wide[r:], og.ring_lengths(np.stack([q * np.cos(a), q * np.sin(a), 0 * a], 1)))
    # (the flare lies in the side and back panels; the front one, between the princess seams, is cut straighter: what width it had hung free between the thighs, in one deep fold)
    ahead = np.abs(np.arange(N) - 45.0)
    ahead = np.minimum(ahead, N - ahead)
    of_flare = 1.0 - (1.0 - FRONT_FLARE) * (1.0 - og.smooth((ahead - 12.0) / 16.0))
    of_flare /= of_flare.mean()
    links = panel_links(ids, wide, tall, np.where(np.arange(len(wide))[:, None] < fit_rows, 0.0, (wide - wide[fit_rows - 1])[:, None]) * (of_flare - 1.0)[None])
    out = og.drape(P[there], held[there], links, hung, 0.7)
    loose = ~held[there]
    P[there] = out
    settled(P, fit_rows - 1)
    out = P[there]
    out[loose] = cloth_body.keep_out(hung, fields.off_skin(out[loose], 0.6), 0.6)
    P[there] = out
    # (no step where the held rows end)
    iron(fit_rows + 5, 60, 0.45, slice(fit_rows + 4, None), 8)
    flat_beside_armhole()
    g = og.Garment()
    g.P, g.ids, g.tall, g.wide, g.fit_rows, g.centre = P, ids, tall, wide, fit_rows, centre
    g.band_rows, g.free_from, g.free_over, g.swing, g.slope, g.kind = 0, fit_rows - 1, 24.0 * scale, 34.0 * scale, slope, "dress"
    g.first, g.last, g.rows_up, g.front_rows, g.scale = first, last, rows_up, front_rows, scale
    g.seams = {0: (0, seam, 90 - seam, 90), 1: (0, 90 - seam, 45, seam, 90)}
    g.zip_rows = (rows_up - front_rows, 45.0 * scale)
    g.finish = finish
    return g


def flared_skirt(fields, marks, scale):
    """Six gores from a waistband at the waist, close over the hips, flaring from there to just over the knee"""
    N = og.N
    band = BAND * scale
    z_top = marks["waist"] + 0.4 * band
    z_fit = marks["hip"] + 1.0 * scale
    z_hem = marks["knee"] + 3.0 * scale
    fitted = np.linspace(z_top, z_fit, 24)
    centre = 0.5 * float(np.mean([fields.ring(z, 3.0, 0.0)[45] - fields.ring(z, 3.0, 0.0)[135] for z in (marks["hip"], marks["waist"])])) + 3.0
    a = 2.0 * np.pi * np.arange(N) / N
    snug = 0.45 + 0.30 * og.smooth((z_top - band - fitted) / (6.0 * scale))       # (the band closer than the cloth over the hips)
    rings = np.array([fields.ring(z, centre, e) for z, e in zip(fitted, snug)])
    for r in range(1, len(rings)):
        rings[r] = np.maximum(rings[r], rings[r - 1] - 0.06)
    rings = ndimage.gaussian_filter(rings, (1.2, 2.0), mode=("nearest", "wrap"))
    top = np.stack([rings * np.cos(a), centre + rings * np.sin(a), np.repeat(fitted[:, None], N, 1)], 2)
    length = (z_fit - z_hem) * 1.02
    slope, count = 3.0, 32
    # (free from a hand under the band: held down to the hip, the cloth went with the hip's own skin, which the thigh crumples in the Run: all its folds and its worst stretch lay there)
    free = int(np.searchsorted(z_top - fitted, band + 5.0 * scale))
    hung = cloth_body.field(fields, float(fitted[free]), 11.0 * scale, barely=top[free:free + int(np.ceil(6.0 * scale / (fitted[0] - fitted[1])))].reshape(-1, 3), seat=3.0, round_hips=HIP_ROUND)
    low, _ = og.flare_rows(hung, 0.75, centre, z_fit, rings[-1], length, slope, count, 11, (7, 8, 9))
    P = np.concatenate([top, low])
    fit_rows = len(top)
    tall = np.array([np.linalg.norm(P[r + 1] - P[r], axis=1).mean() for r in range(len(P) - 1)] + [0.0])
    wide = np.array([og.ring_lengths(P[r]) for r in range(fit_rows)] + list(og.flare_widths(og.ring_lengths(top[-1]), slope, length, count, 15.0)))
    ids = np.arange(P.shape[0] * N).reshape(-1, N)
    behind = 0.5 - 0.5 * np.sin(a)
    held = np.arange(len(P))[:, None] < 5 + (fit_rows - 13) * og.smooth((behind - 0.35) / 0.4)[None]
    out = og.drape(P.reshape(-1, 3), held.ravel(), og.grid_links(ids, wide, tall), hung, 0.7).reshape(P.shape)
    settled(out, 8)
    out = cloth_body.keep_out(hung, fields.off_skin(out.reshape(-1, 3), 0.45), 0.6).reshape(P.shape)
    down = np.concatenate([[0], np.cumsum(tall[:-1])])
    g = og.Garment()
    g.P, g.ids, g.tall, g.wide, g.fit_rows, g.centre = out, ids, tall, wide, fit_rows, centre
    g.band_rows, g.free_from, g.free_over, g.swing, g.slope, g.kind = 4, free, 22.0 * scale, 34.0 * scale, slope, "skirt"
    g.rows_up, g.scale = 0, scale
    g.seams = {0: (0, 29, 61, 90), 1: (0, 29, 45, 61, 90)}
    g.zip_rows = (int(np.searchsorted(down, band)), 18.0 * scale)
    g.finish = finish
    return g


# ---------------------------------------------------------------------------------------------------------------------
# Finishing

@njit(cache=True)
def _closest(q, near, first, around, tris, p, out_t, out_w):
    """Per point the nearest place on the triangles round its nearest vertices"""
    for i in range(len(q)):
        best = 1e30
        for k in range(near.shape[1]):
            for m in range(first[near[i, k]], first[near[i, k] + 1]):
                t = around[m]
                a, b, c = p[tris[t, 0]], p[tris[t, 1]], p[tris[t, 2]]
                ab, ac, ap = b - a, c - a, q[i] - a
                d1, d2 = (ab * ap).sum(), (ac * ap).sum()
                bp = q[i] - b
                d3, d4 = (ab * bp).sum(), (ac * bp).sum()
                cp = q[i] - c
                d5, d6 = (ab * cp).sum(), (ac * cp).sum()
                va, vb, vc = d3 * d6 - d5 * d4, d5 * d2 - d1 * d6, d1 * d4 - d3 * d2
                if d1 <= 0 and d2 <= 0:
                    v, w = 0.0, 0.0
                elif d3 >= 0 and d4 <= d3:
                    v, w = 1.0, 0.0
                elif d6 >= 0 and d5 <= d6:
                    v, w = 0.0, 1.0
                elif vc <= 0 and d1 >= 0 and d3 <= 0:
                    v, w = d1 / (d1 - d3), 0.0
                elif vb <= 0 and d2 >= 0 and d6 <= 0:
                    v, w = 0.0, d2 / (d2 - d6)
                elif va <= 0 and (d4 - d3) >= 0 and (d5 - d6) >= 0:
                    w = (d4 - d3) / ((d4 - d3) + (d5 - d6))
                    v = 1.0 - w
                else:
                    s = va + vb + vc
                    v, w = (vb / s, vc / s) if s != 0 else (0.0, 0.0)
                e = q[i] - (a + ab * v + ac * w)
                d = (e * e).sum()
                if d < best:
                    best = d
                    out_t[i] = t
                    out_w[i, 0], out_w[i, 1], out_w[i, 2] = 1.0 - v - w, v, w


class Surface:
    """The cloth's own surface, for what lies on it"""

    def __init__(self, p, tris, normals):
        self.p, self.t, self.n = p, tris, normals
        order = np.argsort(tris.ravel(), kind="stable")
        self.around = (np.arange(len(tris) * 3) // 3)[order]
        self.first = np.searchsorted(tris.ravel()[order], np.arange(len(p) + 1))
        self.tree = cKDTree(p)

    def on(self, q):
        """The nearest place: its triangle, its weights, the point, the normal"""
        _, near = self.tree.query(q, k=4)
        t, w = np.zeros(len(q), np.int64), np.zeros((len(q), 3))
        _closest(q, near.astype(np.int64), self.first.astype(np.int64), self.around.astype(np.int64), self.t.astype(np.int64), self.p, t, w)
        n = (self.n[self.t[t]] * w[..., None]).sum(1)
        return t, w, (self.p[self.t[t]] * w[..., None]).sum(1), n / np.maximum(np.linalg.norm(n, axis=1, keepdims=True), 1e-9)


class Mesh:
    """Render vertices with where they come from: up to three points of the grid and their weights"""

    def __init__(self):
        self.p, self.n, self.t, self.i, self.w, self.f, self.count = [], [], [], [], [], [], 0

    def add(self, p, n, t, i, w):
        p = np.asarray(p, float).reshape(-1, 3)
        k = len(p)
        n = np.asarray(n, float).reshape(-1, 3)
        self.p.append(p); self.n.append(n / np.maximum(np.linalg.norm(n, axis=1, keepdims=True), 1e-9)); self.t.append(np.asarray(t, float).reshape(-1, 2))
        self.i.append(np.asarray(i).reshape(k, 3)); self.w.append(np.asarray(w, float).reshape(k, 3))
        self.count += k
        return np.arange(self.count - k, self.count)

    def sheet(self, grid, flip=False, closed=False):
        """The cells of a grid of vertex numbers (-1: none) as triangles; the grid goes left to right and down seen from its front"""
        if closed:
            grid = np.concatenate([grid, grid[:, :1]], 1)
        a, b, d, e = grid[:-1, :-1].ravel(), grid[:-1, 1:].ravel(), grid[1:, :-1].ravel(), grid[1:, 1:].ravel()
        m = (a >= 0) & (b >= 0) & (d >= 0) & (e >= 0)
        q = np.stack([a[m], b[m], e[m], d[m]], 1)
        self.f.append(og.quad_tris(q[:, ::-1] if flip else q))

    def arrays(self):
        return [np.concatenate(x) for x in (self.p, self.n, self.t, self.i, self.w, self.f)]


def respace(count, marks, widths, step):
    """Places along count + 1 grid lines (float) so that the lines beside each mark are widths / step away from it: the others make room"""
    k = np.arange(count + 1, dtype=float)
    out = k.copy()
    for m, half in zip(marks, widths):
        off = k - m
        j = np.abs(off)
        e = half / step
        shift = np.where(j >= 1, (e - 1.0) * np.clip(1.0 - (j - 1.0) / 5.0, 0, 1), 0.0)
        out += np.sign(off) * shift
    return out


def loops_of(border):
    after = dict(border)
    out = []
    while after:
        x = min(after)
        loop = [x]
        while after.get(loop[-1]) is not None:
            y = after.pop(loop[-1])
            if y == x:
                break
            loop.append(y)
        out.append(loop)
    return out


def profile_normals(profile):
    """The outward side of a cross-section given from the outside's inner end over the edge to the inside: per point (inward, up)"""
    p = np.asarray(profile, float)
    d = np.diff(p, axis=0)
    d /= np.maximum(np.linalg.norm(d, axis=1, keepdims=True), 1e-9)
    n = np.stack([d[:, 1], -d[:, 0]], 1)                    # (going to the edge the way in falls: the outside is up)
    out = np.concatenate([n[:1], n[:-1] + n[1:], n[-1:]])
    return out / np.maximum(np.linalg.norm(out, axis=1, keepdims=True), 1e-9)


def finish(g, body, kind, layout=None):
    pos, tris, skin, marks = body
    N = og.N
    P, ids, rows = g.P, g.ids, len(g.P)
    have = ids >= 0
    dress = g.kind == "dress"
    straps = list(range(g.first, g.last + 1)) + list(range(90 - g.last, 91 - g.first)) if dress else []
    weld = ids.copy()
    for j in straps:
        weld[0, (N - j) % N] = weld[0, j]
    flat = np.zeros((int(ids.max()) + 1, 3))
    flat[ids[have]] = P[have]
    q, qr, qc = og.quads(weld)
    base_tris = og.quad_tris(q)
    normal = og.vertex_normals(flat, base_tris)
    for j in straps:
        normal[ids[0, (N - j) % N]] = normal[ids[0, j]]
    down = np.concatenate([[0], np.cumsum(g.tall[:-1])])

    # ---- the panels: the grid's columns and last rows moved to the seams' strips and the hem's
    uv = og.pattern_uv(g)[0] if layout is None else layout
    lo, hi = np.nanmin(uv.reshape(-1, 2), 0), np.nanmax(uv.reshape(-1, 2), 0)
    margin = 3.0
    cell = hi - lo + 2 * margin
    size = max(2 * cell[0], cell[1] / (1.0 - (ROWS + GUTTER) / SHEET))
    head = (ROWS + GUTTER) / SHEET
    mesh = Mesh()
    step_of = np.array([np.nanmean(np.linalg.norm(np.diff(P[r][have[r]], axis=0), axis=1)[np.diff(np.where(have[r])[0]) == 1]) if have[r].sum() > 3 else g.wide[r] for r in range(rows)])
    row_at = respace(rows - 1, [rows - 1], [HEM], g.tall[rows - 2])
    if dress:
        row_at += respace(rows - 1, [0], [SEAM], g.tall[0]) - np.arange(rows)       # (the shoulder seam)
    waist = g.free_from if dress and WAIST_SEAM else None
    if waist is not None:
        row_at += respace(rows - 1, [waist], [WAIST_SEAM], g.tall[waist]) - np.arange(rows)
    hem_row = rows - 2                                     # (the render row at the hem's inner edge)

    def mix(r, c, panel):
        """The place (row, column of the panel, floats) as four of the grid's points, NaN safe: ids (4), weights (4)"""
        r0, c0 = np.clip(np.floor(r + 1e-9).astype(int), 0, rows - 2), np.clip(np.floor(c + 1e-9).astype(int), 0, 89)
        fr, fc = r - r0, c - c0
        i = np.stack([ids[r0 + dr, (c0 + dc + 90 * panel) % N] for dr in (0, 1) for dc in (0, 1)], 1)
        w = np.stack([(fr if dr else 1 - fr) * (fc if dc else 1 - fc) for dr in (0, 1) for dc in (0, 1)], 1)
        w = np.where(i < 0, 0.0, w)
        return np.where(i < 0, 0, i), w / np.maximum(w.sum(1, keepdims=True), 1e-9)

    def three(i, w):
        """The three heaviest of a mix"""
        o = np.argsort(-w, 1)[:, :3]
        i, w = np.take_along_axis(i, o, 1), np.take_along_axis(w, o, 1)
        return i, w / np.maximum(w.sum(1, keepdims=True), 1e-9)
    lines = []
    seam_ways = []
    for panel in (0, 1):
        ks = np.arange(91)
        cols = np.zeros((rows, 91))
        for r in range(rows):
            width = min(SEAM, 4.4 * step_of[r])
            cols[r] = np.clip(respace(90, g.seams[panel], [width] * len(g.seams[panel]), step_of[r]), 0, 90)
        exist = np.array([[ids[r, (k + 90 * panel) % N] >= 0 for k in ks] for r in range(rows)])
        rr = np.repeat(row_at[:, None], 91, 1)
        # (a border stays where it was cut: at the strap's edges no column moves)
        i4, w4 = mix(rr.ravel(), cols.ravel(), panel)
        place = (flat[i4] * w4[..., None]).sum(1)
        n4 = (normal[i4] * w4[..., None]).sum(1)
        r0, c0 = np.clip(np.floor(rr).astype(int), 0, rows - 2), np.clip(np.floor(cols + 1e-9).astype(int), 0, 89)
        fr, fc = (rr - r0)[..., None], (cols - c0)[..., None]
        L = uv[panel]
        t4 = np.nansum(np.stack([np.nan_to_num(L[r0 + a, c0 + b]) * (fr if a else 1 - fr) * (fc if b else 1 - fc) for a in (0, 1) for b in (0, 1)]), 0)
        share4 = sum((~np.isnan(L[r0 + a, c0 + b][..., :1])) * (fr if a else 1 - fr) * (fc if b else 1 - fc) for a in (0, 1) for b in (0, 1))
        t4 = t4 / np.maximum(share4, 1e-9)
        st = np.stack([(t4[..., 0] - lo[0] + margin + panel * cell[0]) / size, head + (t4[..., 1] - lo[1] + margin) / size], 2)
        i3, w3 = three(i4, w4)
        place, n4 = place.reshape(rows, 91, 3), n4.reshape(rows, 91, 3)
        i3, w3 = i3.reshape(rows, 91, 3), w3.reshape(rows, 91, 3)
        strip = np.zeros(91, bool)                          # (the columns whose cells to the right belong to a seam's strip)
        for m in g.seams[panel]:
            strip[max(m - 1, 0)] = True
            strip[min(m, 90)] = True
        strip[90] = False
        body_rows = np.arange(1 if dress else 0, hem_row + 1)
        pieces = [body_rows] if waist is None else [body_rows[body_rows < waist], body_rows[body_rows > waist]]     # (over and under the waist's seam)

        def patch(columns, rows_of, coords):
            """A piece of the panel with a texture of its own: its vertices, its cells"""
            grid = np.full((len(rows_of), len(columns)), -1)
            m = exist[np.ix_(rows_of, columns)]
            R, C = np.meshgrid(rows_of, columns, indexing="ij")
            grid[m] = mesh.add(place[R[m], C[m]], n4[R[m], C[m]], coords[m], i3[R[m], C[m]], w3[R[m], C[m]])
            mesh.sheet(grid)
            return grid
        # the panels between the seams
        edges = [k for k in range(91) if not strip[k] or (k > 0 and not strip[k - 1])]
        start = None
        for k in range(91):
            if not strip[k] and k < 90:
                start = k if start is None else start
            elif start is not None:
                columns = np.arange(start, k + 1)
                for piece in pieces:
                    grid = patch(columns, piece, st[np.ix_(piece, columns)])
                    R, C = np.meshgrid(piece, columns, indexing="ij")
                    m = grid >= 0
                    off = np.min([np.abs(C - s) for s in g.seams[panel]], 0) * g.wide[R]
                    # (the way to the next seam across: the hem's, or the waist's, both pucker the cloth the same way)
                    across = down[-1] - down[R]
                    across = across if waist is None else np.minimum(across, HEM + np.maximum(np.abs(row_at[R] - waist) * g.tall[waist] - WAIST_SEAM, 0))
                    lines.append(np.stack([grid[m], across[m], down[R[m]], off[m], (C[m] - 45) * g.wide[R[m]]], 1))
                start = None
        # the seams: down along the strip, from its seam's left to its right
        for m in g.seams[panel]:
            columns = np.array([c for c in (m - 1, m, m + 1) if 0 <= c <= 90])
            line = place[:, min(max(m, 0), 90)]
            ok = exist[:, m]
            run = np.concatenate([[0], np.cumsum(np.nan_to_num(np.linalg.norm(np.diff(np.where(ok[:, None], line, np.nan), axis=0), axis=1)))])
            run = (run - run[np.where(ok)[0][0]] + 1.7 * m) / TILE
            seam_ways.append((panel, m))
            toward = -1.0 if m > 45 else 1.0                # (its edge stitch lies on the side of the panel's middle)
            for piece in pieces:
                coords = np.zeros((len(piece), len(columns), 2))
                coords[..., 0] = run[piece][:, None]
                coords[..., 1] = strip_v("seam", SEAM + toward * SEAM * np.sign(columns - m))[None]
                patch(columns, piece, coords)
        if waist is not None:
            # the waist's seam, all round, its edge stitch on the bodice
            whole = N * g.wide[waist]
            coords = np.zeros((3, 91, 2))
            coords[..., 0] = 1.0 - ((cols[waist] + 90 * panel) * g.wide[waist] / whole * max(round(whole / TILE), 1))[None]
            coords[..., 1] = strip_v("seam", [SEAM + WAIST_SEAM, SEAM, SEAM - WAIST_SEAM])[:, None]
            patch(ks, np.arange(waist - 1, waist + 2), coords)
        if dress:
            # the shoulder seam, across each strap
            for columns in (np.arange(g.first, g.last + 1), np.arange(90 - g.last, 91 - g.first)):
                run = np.concatenate([[0], np.cumsum(np.linalg.norm(np.diff(place[0, columns], axis=0), axis=1))]) / TILE
                coords = np.zeros((2, len(columns), 2))
                coords[..., 0] = run[None] if panel == 0 else 1.0 - run[None]
                coords[..., 1] = strip_v("seam", [SEAM, 2 * SEAM] if panel == 0 else [SEAM, 0.0])[:, None]
                patch(columns, np.array([0, 1]), coords)

        # the hem's band, outside
        length = np.arange(91) * g.wide[-1] + (0 if panel == 0 else 90 * g.wide[-1])
        whole = N * g.wide[-1]
        along = (cols[-1] * g.wide[-1] + 90 * panel * g.wide[-1]) / whole * max(round(whole / TILE), 1)
        coords = np.zeros((2, 91, 2))
        coords[..., 0] = along[None]
        coords[..., 1] = strip_v("hem", [0.0, HEM])[:, None]
        patch(ks, np.array([hem_row, rows - 1]), coords)
        if panel == 0:
            hem_front = (place[-1].copy(), n4[-1].copy(), i3[-1].copy(), w3[-1].copy(), along.copy())
        else:
            hem_ring = [np.concatenate([x[:-1], y]) for x, y in zip(hem_front, (place[-1], n4[-1], i3[-1], w3[-1], along))]
    panel_count = mesh.count

    # ---- what lies on the cloth
    surface = Surface(flat, base_tris, normal)

    def ride(p, lift, dirs):
        """Points on the cloth, lifted off it: (place, normal, sources, weights)"""
        t, w, at, n = surface.on(p)
        return at + n * np.asarray(lift, float).reshape(-1, 1), n, base_tris[t], w

    edge = {}
    for a, b, e, d in q:
        for x, y in ((a, b), (b, e), (e, d), (d, a)):
            edge[(x, y)] = True
    border = [(x, y) for (x, y) in edge if (y, x) not in edge]
    into = np.zeros_like(flat)
    for a, b, e, d in q:
        middle = (flat[a] + flat[b] + flat[e] + flat[d]) / 4
        for x in (a, b, e, d):
            into[x] += middle - flat[x]
    row_of = np.zeros(len(flat), int)
    row_of[ids[have]] = np.where(have)[0]
    sunk = np.zeros(len(flat))                               # (the panel's own edge goes under the tape)
    loops = [np.array(x) for x in loops_of(border)]
    hem_loop = [x for x in loops if (row_of[x] == rows - 1).all()]
    top_loops = [x for x in loops if not (row_of[x] == rows - 1).all()]

    def frame(loop):
        """A border loop's points, the way along it, into the cloth, off it"""
        p, n = flat[loop], normal[loop]
        t = np.roll(p, -1, 0) - np.roll(p, 1, 0)
        t = ndimage.gaussian_filter1d(t, 1.0, axis=0, mode="wrap")
        t /= np.linalg.norm(t, axis=1, keepdims=True)
        w = np.cross(n, t)
        w *= np.sign((w * into[loop]).sum(1).mean())
        w /= np.linalg.norm(w, axis=1, keepdims=True)
        run = np.concatenate([[0], np.cumsum(np.linalg.norm(np.roll(p, -1, 0) - p, axis=1))])
        return p, n, t, w, run

    def tape(p, n, w, u, profile, strip, sources=None, closed_u=None):
        """A cross-section carried along a border. profile: (in from the edge, off the cloth, across the strip) from the outside's inner end over the edge to the inside"""
        prof = np.asarray(profile, float)
        pn = profile_normals(prof[:, :2])
        grid = []
        for (a, h, v), (na, nh) in zip(prof, pn):
            if a > 0.04:
                at, m, i, k = ride(p + w * (a if np.isscalar(a) else 1.0), h, None)
            else:
                _, _, i, k = ride(p, 0.0, None)
                at, m = p + w * a + n * h, n
            grid.append(mesh.add(at, w * na + m * nh, np.stack([u, np.full(len(u), strip_v(strip, v))], 1), i, k))
        return np.array(grid)

    def sheet_out(grid):
        """A strip's cells, wound to the side its own normals show (all its cells asked: a tape's first row is half a millimetre wide, and a fold of the skin turns that)"""
        p, m = np.concatenate(mesh.p), np.concatenate(mesh.n)
        a, b, d = grid[:-1, :-1], grid[:-1, 1:], grid[1:, :-1]
        face = np.cross(p[d] - p[a], p[b] - p[a])            # (Unreal's: (C - A) x (B - A) with A, B, E, D left to right, then down)
        mesh.sheet(grid, flip=(face * (m[a] + m[b] + m[d])).sum() < 0)
    if dress:
        for loop in top_loops:
            p, n, t, w, run = frame(loop)
            start = int(np.argmin(p[:, 2]))                  # (the tape's ends meet at its lowest place: under the arm; the neck's behind)
            if np.ptp(p[:, 0]) > 10 and (np.abs(p[:, 0]) < 1).any() and p[:, 0].min() < -4 and p[:, 0].max() > 4:
                behind = np.abs(p[:, 0]) + 100.0 * (p[:, 1] > g.centre)
                start = int(np.argmin(behind))
            order = np.roll(np.arange(len(p)), -start)
            order = np.concatenate([order, order[:1]])
            p, n, w = p[order], n[order], w[order]
            d = np.concatenate([[0], np.cumsum(np.linalg.norm(np.diff(p, axis=0), axis=1))])
            u = d / d[-1] * max(round(d[-1] / TILE * 4), 1) / 4.0
            sunk[loop] = 0.05
            profile = [(TAPE, 0.030, 0.0), (TAPE - 0.05, 0.075, 0.06), (0.36, 0.100, 0.36), (0.08, 0.085, 0.65), (-0.03, 0.02, 0.76), (-0.03, -0.06, 0.84), (0.10, -0.115, 0.99), (0.30, -0.10, 1.19)]
            sheet_out(tape(p, n, w, u, profile, "tape"))
            # (no facing: a bound edge has none. A millimetre inside the cloth it came out through the straps on a body that is not a fixed type)
    else:
        waistband(g, mesh, flat, ids, normal, down, ride, sheet_out, sunk)

    # ---- the hem turned up inside
    p, n, i, k, u = hem_ring
    t = np.roll(p, -1, 0) - np.roll(p, 1, 0)
    t[0] = t[-1] = p[1] - p[-2]
    t /= np.linalg.norm(t, axis=1, keepdims=True)
    w = np.cross(n, t)
    w *= np.sign(w[:, 2].mean())
    grid = [mesh.add(p, n, np.stack([u, np.full(len(u), strip_v("hem", HEM))], 1), i, k)]
    for a, h, v, na, nh in ((-0.07, -0.05, HEM + 0.09, -1.0, 0.1), (-0.05, -0.14, HEM + 0.18, -0.8, -0.6), (0.12, -0.20, HEM + 0.33, 0.0, -1.0)):
        grid.append(mesh.add(p + w * a + n * h, w * na + n * nh, np.stack([u, np.full(len(u), strip_v("hem", v))], 1), i, k))
    at, m, i2, k2 = ride(p + w * (HEM - 0.35), -0.10, None)
    grid.append(mesh.add(at, -m, np.stack([u, np.full(len(u), strip_v("hem", 3.65))], 1), i2, k2))
    sheet_out(np.array(grid))

    # ---- the zip's pull, at the top of the centre back seam
    zip_pull(g, mesh, ride, flat, ids, down)

    V, Nrm, T, src, weight, F = mesh.arrays()
    # (the panel's edge under its tape)
    V[:panel_count] -= Nrm[:panel_count] * (sunk[src[:panel_count]] * weight[:panel_count]).sum(1)[:, None]
    F = F[np.linalg.norm(np.cross(V[F[:, 1]] - V[F[:, 0]], V[F[:, 2]] - V[F[:, 0]]), axis=1) > 1e-7]
    lines = np.concatenate(lines)
    panel_lines = np.full((len(V), 4), np.nan)
    panel_lines[lines[:, 0].astype(int)] = lines[:, 1:]

    m = simulation(g, (pos, tris, skin, marks), flat, row_of, down, np.concatenate([flat[x] for x in loops]), surface, have)
    own, share_of_row, sim_rows = m.pop("own"), m.pop("share_of_row"), m.pop("sim_rows")
    # (each vertex drawn from five of the simulation's triangles, a cubic B-spline over its rows and columns: on one alone the folds were flat facets 4 cm wide and the hem a chain)
    col_of = np.zeros(int(ids.max()) + 1)
    col_of[ids[have]] = np.where(have)[1]
    turn = col_of[src] - col_of[src[:, :1]]
    at_col = (col_of[src[:, 0]] + ((turn - N * np.round(turn / N)) * weight).sum(1)) % N
    at_row = np.interp((row_of[src] * weight).sum(1), sim_rows, np.arange(len(sim_rows)), left=-1.0)
    grid = np.arange(len(m["S"])).reshape(1, len(sim_rows), -1)
    grid = np.concatenate([grid, grid[:, :, :1]], 2)
    from palazzo import smooth_near
    near, near_weight = smooth_near(m["S"], grid, np.stack([np.zeros(len(at_col)), at_row, at_col / SIM_COLUMN], 1))
    near_weight[at_row < 0] = -1.0
    by_id = own[have][np.argsort(ids[have])]
    W = (by_id[src] * weight[..., None]).sum(1)
    share = (share_of_row[row_of[src]] * weight).sum(1)
    return dict(garment=kind, V=V, N=Nrm, T=T, F=F, share=share, W=W, uv_cm=size, layout=uv, lines=panel_lines, ride=near, ride_weight=near_weight, waist_cm=np.array(down[waist] if waist is not None else 0.0), **m)


def waistband(g, mesh, flat, ids, normal, down, ride, sheet_out, sunk):
    """A band of its own over the skirt's first rows, two layers of cloth and what stiffens them, closed behind with a tab and a button"""
    N, width = og.N, BAND * g.scale
    c0 = 135.0
    lap = 2.4 / g.wide[0]                                   # (the tab passes the closing by 2.4 cm)
    c = np.concatenate([np.arange(0, N, 1.0), np.linspace(N, N + lap, 7)]) + c0
    passed = c - c0 - N

    def at(column, d):
        """Down the grid from the top edge: the place and the normal"""
        r = np.interp(d, down, np.arange(len(down)))
        r0 = min(int(r), len(down) - 2)
        k0 = np.floor(column).astype(int)
        fc, fr = (column - k0)[:, None], r - r0
        out = []
        for a in (flat, normal):
            x = lambda rr: a[ids[rr, k0 % N]] * (1 - fc) + a[ids[rr, (k0 + 1) % N]] * fc
            out.append(x(r0) * (1 - fr) + x(r0 + 1) * fr)
        n = out[1] / np.linalg.norm(out[1], axis=1, keepdims=True)
        return out[0], n
    top, n_top = at(c, 0.0)
    run = np.concatenate([[0], np.cumsum(np.linalg.norm(np.diff(top, axis=0), axis=1))])
    u = run / TILE
    lift = np.where(passed > -1.2, 0.17 * og.smooth((passed + 1.2) / 1.2), 0.0)       # (the tab lies on the band's other end)
    lift = np.where(passed > 0, 0.17, lift)
    profile = [(width + 0.02, 0.02, 3.95), (width - 0.03, 0.12, 3.87), (width - 0.35, 0.165, 3.55), (0.5 * width, 0.175, 2.1), (0.30, 0.165, 0.62), (0.06, 0.13, 0.36),
               (-0.06, 0.04, 0.22), (-0.06, -0.06, 0.12)]
    pn = profile_normals([(a, h) for a, h, _ in profile])
    grid, up = [], np.array([0.0, 0.0, 1.0])
    for (a, h, v), (na, nh) in zip(profile, pn):
        p, n = at(c, max(a, 0.0))
        into = at(c, 0.6)[0] - top
        into /= np.linalg.norm(into, axis=1, keepdims=True)
        p = p + into * min(a, 0.0)
        _, _, i, k = ride(p, 0.0, None)
        grid.append(mesh.add(p + n * (h + lift)[:, None], into * na + n * nh, np.stack([u, np.full(len(u), strip_v("band", v))], 1), i, k))
    sheet_out(np.array(grid))
    outside = np.array(grid)
    # its inside
    whole = passed <= 0
    grid = []
    for a, h, v in ((-0.06, -0.06, 0.1), (0.05, -0.12, 0.3), (0.5 * width, -0.12, 1.7), (width - 0.1, -0.10, 3.3)):
        p, n = at(c[whole], max(a, 0.0))
        into = at(c[whole], 0.6)[0] - top[whole]
        into /= np.linalg.norm(into, axis=1, keepdims=True)
        p = p + into * min(a, 0.0)
        _, _, i, k = ride(p, 0.0, None)
        grid.append(mesh.add(p + n * h, -n, np.stack([u[whole], np.full(int(whole.sum()), strip_v("facing", v))], 1), i, k))
    sheet_out(np.array(grid))
    # the tab's end: from its outside down to the band
    V, S, W = np.concatenate(mesh.p), np.concatenate(mesh.i), np.concatenate(mesh.w)
    end = outside[:, -1]
    along = V[outside[3, -1]] - V[outside[3, -2]]
    along /= np.linalg.norm(along)
    n_end = n_top[-1]
    upper = mesh.add(V[end], np.repeat(along[None], len(end), 0), np.stack([np.linspace(0.02, 0.27, len(end)), np.full(len(end), strip_v("facing", 1.5))], 1), S[end], W[end])
    lower = mesh.add(V[end] - n_end * 0.19, np.repeat(along[None], len(end), 0), np.stack([np.linspace(0.02, 0.27, len(end)), np.full(len(end), strip_v("facing", 1.7))], 1), S[end], W[end])
    sheet_out(np.array([upper, lower]))
    # the button, on the tab
    p, n = at(np.array([c0 + N + lap * 0.42]), 0.5 * width)
    disc(mesh, ride, p[0], n[0], np.cross(n[0], up), 0.80 * g.scale ** 0.5, 0.17 + 0.175, 0.2)
    first = np.arange(len(down)) <= np.searchsorted(down, width * 0.8)
    sunk[ids[first].ravel()] = 0.05


PARTS = {"button": (1.1, 1.1), "pull": (4.0, 1.1)}          # their middle on the strip of small parts (cm)


def disc(mesh, ride, p, n, x, radius, lift, height, name="button"):
    """A button: a flat disc with a raised rim"""
    x = x / np.linalg.norm(x)
    y = np.cross(n, x)
    cu, cv = PARTS[name]
    a = np.linspace(0, 2 * np.pi, 25)
    grid = []
    _, _, i, k = ride(p[None], 0.0, None)
    for r, h, nr, nh in ((0.02, 0.62, 0.0, 1.0), (0.60, 0.62, -0.2, 1.0), (0.74, 0.95, -0.3, 1.0), (0.90, 0.92, 0.6, 0.8), (1.0, 0.55, 1.0, 0.1), (0.97, 0.0, 1.0, -0.1)):
        ring = np.cos(a)[:, None] * x + np.sin(a)[:, None] * y
        q = p + ring * (r * radius) + n * (lift + h * height)
        t = np.stack([(cu + np.cos(a) * r) / TILE, strip_v("parts", cv + np.sin(a) * r)], 1)
        grid.append(mesh.add(q, ring * nr + n * nh, t, np.repeat(i, len(a), 0), np.repeat(k, len(a), 0)))
    grid = np.array(grid)
    P = np.concatenate(mesh.p)
    face = np.cross(P[grid[2, :-1]] - P[grid[1, :-1]], P[grid[1, 1:]] - P[grid[1, :-1]]).sum(0)
    mesh.sheet(grid, flip=face @ n < 0)


def zip_pull(g, mesh, ride, flat, ids, down):
    """The small tongue a concealed zip is closed with, at the top of the centre back seam"""
    row = g.zip_rows[0] + (1 if g.kind == "dress" else 0)
    p = flat[ids[row, 135]]
    way = flat[ids[row + 3, 135]] - p
    way /= np.linalg.norm(way)
    _, n, i, k = ride(p[None], 0.0, None)
    n = n[0]
    side = np.cross(n, way)
    side /= np.linalg.norm(side)
    cu, cv = PARTS["pull"]
    outline = [(0.0, 0.07), (0.25, 0.10), (0.9, 0.17), (1.35, 0.24), (1.6, 0.19), (1.72, 0.06)]
    grid = []
    start = 0.85 if g.kind == "dress" else 0.25
    for across, h, ns in ((-1.0, 0.03, -1.0), (-0.7, 0.13, -0.3), (0.0, 0.15, 0.0), (0.7, 0.13, 0.3), (1.0, 0.03, 1.0)):
        q = np.array([p + way * (start + d) + side * half * across for d, half in outline])
        at, m, i, k = ride(q, h, None)
        t = np.array([((cu + half * across * 2.0) / TILE, strip_v("parts", cv - 0.8 + d)) for d, half in outline])
        grid.append(mesh.add(at, m + side * ns, t, i, k))
    grid = np.array(grid)
    P = np.concatenate(mesh.p)
    face = np.cross(P[grid[2, :-1]] - P[grid[1, :-1]], P[grid[1, 1:]] - P[grid[1, :-1]]).sum(0)
    mesh.sheet(grid, flip=face @ n < 0)


def simulation(g, body, flat, row_of, down, edges_at, surface, have):
    """The simulation mesh, the hanging part's own weights and how the skin is drawn under it: own_garments.finish's, but for the skin near the edges"""
    pos, tris, skin, marks = body
    N, P, ids, rows = og.N, g.P, g.ids, len(g.P)
    start = max(g.free_from - 4, g.rows_up if g.kind == "dress" else 0)
    sim_rows = [start]
    for r in range(start + 1, rows):
        if down[r] - down[sim_rows[-1]] >= SIM_ROWS[r >= g.free_from + 8] - 0.05:
            sim_rows.append(r)
    if rows - 1 - sim_rows[-1] <= 1:
        sim_rows[-1] = rows - 1
    else:
        sim_rows.append(rows - 1)
    cols = np.arange(0, N, SIM_COLUMN)
    S = P[np.ix_(sim_rows, cols)]
    sid = np.arange(S.shape[0] * S.shape[1]).reshape(S.shape[:2])
    st = []
    for r in range(len(sid) - 1):
        for c in range(len(cols)):
            a, b, d, e = sid[r, c], sid[r, (c + 1) % len(cols)], sid[r + 1, c], sid[r + 1, (c + 1) % len(cols)]
            st += [(a, b, e), (a, e, d)] if (r + c) % 2 == 0 else [(a, b, d), (b, e, d)]
    sim_down = down[sim_rows] - down[g.free_from]
    limit = np.minimum(np.where(sim_down <= 0, 0.0, 2.0 * g.swing * og.smooth(0.5 * sim_down / g.free_over)), g.swing)

    names = ["pelvis", "spine_01", "spine_02", "spine_03", "spine_04", "spine_05", "clavicle_l", "clavicle_r", "neck_01", "thigh_l", "thigh_r"]
    joint = np.array([og.main_joint(n, names) for n in skin.names])
    body_w = np.zeros((len(pos), len(names)))
    np.add.at(body_w, (np.arange(len(pos))[:, None], joint[skin.bones]), skin.weights)
    not_arm = np.where(skin.arm < 0.3)[0]
    _, near = cKDTree(pos[not_arm]).query(flat, k=3)
    grid = np.zeros((rows, N, len(names)))
    grid[have] = body_w[not_arm[near]].mean(1)[ids[have]]
    known = have.astype(float)[..., None]

    def blur(sr, sc):
        f = lambda x: ndimage.gaussian_filter(x, (sr, sc, 0), mode=("nearest", "wrap", "nearest"))
        return f(grid * known) / np.maximum(f(known), 1e-6)
    hang = np.clip((down - down[g.free_from]) / max(down[-1] - down[g.free_from], 1.0), 0, 1)[:, None, None]
    first = og.smooth(hang / 0.35)
    own = blur(1.5, 2.5) * (1 - first) + blur(3.0, 6.0) * first
    z = np.where(have, P[..., 2], 0.0)
    below = og.smooth((marks["hip"] + 3.0 - z) / max(marks["hip"] - marks["crotch"] + 9.0, 4.0))[..., None]
    left = og.smooth(0.5 + np.where(have, P[..., 0], 0.0) / (2.0 * 6.5 * (marks["armpit"] / 116.4)))[..., None]
    legs = np.zeros_like(own)
    legs[..., 9:10], legs[..., 10:11] = left, 1.0 - left
    own = own * (1 - below) + legs * below
    own /= np.maximum(own.sum(-1, keepdims=True), 1e-6)
    share_of_row = og.smooth((down - down[g.free_from] + 1.0) / (0.5 * g.free_over))

    # the skin: covered where the cloth lies over it along its own normal (a fold of flesh beside an armhole is not). Gone 2.8 cm inside the edges, drawn in the less
    # the nearer the edge is, so that an edge may lie on it
    d, near = cKDTree(flat).query(pos)
    n_body = og.vertex_normals(pos, tris)
    trunk = skin.arm < 0.35
    some = np.where(trunk & (d < 6.0) & (row_of[near] <= g.free_from + 2))[0]
    inset, was, there = np.full(len(some), -1.0), None, None
    borders = cKDTree(edges_at)
    for s in np.arange(-0.6, 3.61, 0.4):
        q = pos[some] + n_body[some] * s
        _, _, at, n = surface.on(q)
        side = np.einsum("ij,ij->i", q - at, n)
        aside = np.linalg.norm(q - at - side[:, None] * n, axis=1)
        if was is not None:
            hit = (inset < 0) & (was < 0) & (side >= 0) & (np.minimum(aside, there) < 0.12)
            inset[hit] = borders.query(at[hit])[0]
        was, there = side, aside
    fitted = np.zeros(len(pos), bool)
    fitted[some[(inset >= 0) & (row_of[near[some]] <= g.free_from)]] = True
    value = np.ones(len(pos))
    value[some] = np.where(inset >= 0, np.interp(inset, [0.0, 0.5, 1.6, 2.8], [0.86, 0.70, 0.40, 0.0]), 1.0)
    value[~fitted] = 1.0
    hem_z = float(np.nanmean(P[-1, :, 2]))
    hung = trunk & (pos[:, 2] > hem_z) & (pos[:, 2] < float(np.nanmean(P[g.free_from, :, 2])) + 3.0) & ~fitted
    ramp = og.smooth((pos[:, 2] - hem_z - 3.0) / 10.0)
    # (over the hips it is not drawn at all: the hem never comes up that far, and a thigh that goes forward took a hip's flesh through the cloth. Bent forward, with the cloth held
    # under a T-shirt, the flesh came out down to the crotch's height; squatting, the thighs' upper side a hand over the hem. Between the legs, where one looks up under the hem, it stays)
    rise = pos[:, 2] - marks["crotch"]
    ways = n_body * np.sign((n_body * (pos - pos[trunk].mean(0)))[trunk].sum())
    between = (ways[:, 0] * np.sign(pos[:, 0]) < -0.2) & (rise < 3.0 * g.scale)
    from_hem = np.minimum(hem_z - marks["crotch"] + FRONT_BARE[g.kind] * g.scale, -6.0 * g.scale)
    front = og.smooth((ways[:, 1] - 0.1) / 0.4)
    start = np.where(between, 2.0 * g.scale, (1.0 - front) * -6.0 * g.scale + front * from_hem)
    over_hips = og.smooth((rise - start) / (5.0 * g.scale))
    value = np.where(hung, np.minimum(value, (1.0 - 0.72 * ramp) * (1.0 - over_hips)), value)
    value = np.where(value < 0.05, 0.0, value)
    _, one = np.unique(np.round(pos * 100).astype(np.int64), axis=0, return_inverse=True)
    most = np.zeros(one.max() + 1)
    np.maximum.at(most, one.ravel(), value)
    return dict(names=names, sim_rows=np.array(sim_rows), S=S.reshape(-1, 3), ST=np.array(st), limit=np.repeat(limit[:, None], len(cols), 1).ravel(),
                sim_share=np.repeat(share_of_row[sim_rows][:, None], len(cols), 1).ravel(), SW=own[np.ix_(sim_rows, cols)].reshape(-1, len(names)),
                skin=most[one.ravel()], own=own, share_of_row=share_of_row)


def register(module):
    """own_garments.py calls this with itself"""
    global og
    og = module

    def with_trunk(cut):
        def run(fields, marks, scale):
            if not hasattr(fields, "trunk"):
                fields.trunk = Trunk(fields, fields.skin, fields.body_count)
            return cut(fields, marks, scale)
        return run
    og.DESIGNS["FlaredSkirt"] = with_trunk(flared_skirt)
    og.DESIGNS["SwingDress"] = with_trunk(swing_dress)
