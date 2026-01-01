"""The game's own long open coat (Docs/CYCLE8: clothes): soft wool, collar and lapels, set-in sleeves, open at the front, a vent behind, knee length, worn OVER a
top (the outer layer). Designed and made here, no part of it from anyone else's garment. Built on own_garments.py (the body's fields, the drape's solver, the file
that MwhWardrobeData -Mode=OwnGarments reads), as a module of its own. For each of the 18 fixed body types:

  1. the trunk: one sheet of rows x columns from the left front edge round the back to the right front edge (no cloth between the edges: the coat is open).
     Over the shoulders a yoke laid on the skin between its edges (the shoulder seam on the shoulder's crest, the armhole round the shoulder joint, the neckline
     round the neck), rings with a coat's ease from under the arm to the hips, a slight A-line from there to the knee with a slit behind (the vent:
     the left half laps over the right, which goes on under it)
  2. draped: own_garments' cloth solver lets everything below the chest fall into its folds (the fronts and the two sides of the vent hang free)
  3. the sleeves: a tube round each arm's own sections with a sleeve's ease, hanging on the arm's upper side, set into the armhole point by point (the cap)
  4. the revers: the lapel folded back from the break to the gorge, the collar (stand, fold, fall) from the gorge round the neck, each lying on the trunk
  5. finished: every free edge with thickness and a facing, the pattern laid out panel by panel (fronts, back, sleeves, collar, lapels), skin weights of its own
     (the arms' too), a coarser simulation mesh of the trunk below the break with how far each point may swing (the sleeves in it as points that stay), and the body's
     skin drawn under it. The file also says which piece a point is of (the trunk's halves, the sleeves, the underlap: the cloth of one is never bound to another beside it)
     and how deep a vertex lies in from the open edges (what lies deep under the coat the game does not draw)

  python coat.py --weights <prefix of an mwh.outfitdump> --out <folder> [--types f_med_nrw,...] [--npz] [--jobs 8] [--saved <the project's Saved>]
  python coat.py --view <out.jpg> --out <folder> [--types ...]        # pictures of what --npz wrote: the dummy dressed (a tunic, trousers) under the coat

Then its textures, and its assets by the commandlet that makes the other garments of our own (own_garments.json has its entry: slot Outer, the colours):

  python coat_textures.py <folder> <folder>/tex
  Tools/wardrobe_data.ps1 -Mode OwnGarments -Args "-Garments=<...>/Tools/garments/own_garments.json -Files=<folder> -Textures=<folder>/tex -Only=WoolCoat -BodyDumps=<the folder with bt_<type>_body_{pos,idx,uv}.bin, Saved/MwhP2 by default> [-Tiles=<folder of tile_WoolCoat.png>]"

Writes WoolCoat_<type>.mwhg. The columns, rows and sheets are the same on every type (one set of textures). In the game it is worn on the layer over the top, the bottom and the
shoes (MwhWardrobe::LayerOuter): lifted over them where they need the room; what of them lies under its still part is tucked in; what lies under its swinging part is drawn where an open front
may show it (mwh.Outfit.CoatOpen, mwh.Outfit.CoatCoverMm), a skirt there is kept inside the coat (mwh.Outfit.UnderCoatGapMm, mwh.Cloth.Drape.UnderCoatCm)."""
import argparse
import json
import multiprocessing
import os
import sys

import numpy as np
from scipy import ndimage
from scipy.spatial import ConvexHull, cKDTree

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))
import own_garments as og                                     # noqa: E402
from own_garments import smooth                               # noqa: E402

GARMENT = "WoolCoat"
# the trunk's columns of a half, from the front edge: the front, the armhole's floor, the back to the centre
N_F, N_A, N_B, N_NECK = 20, 16, 30, 10
HALF = N_F + N_A + N_B + 1
NC = 2 * HALF
A_F, SEAM, A_B, CB = N_F, N_F + N_A // 2, N_F + N_A, HALF - 1    # the armhole's front edge, the side seam, its back edge, the centre back's left column
NP_B = A_B + N_F                                                   # the neck point on the back's top row
PHI = (26.0, 80.0, 128.0, 179.6)                                   # degrees from the front's middle towards the wearer's left, of those columns
R_U, N_FIT, N_FLARE = 18, 27, 27                                   # rows: the yoke, under the arm to the hips, the hips to the hem
ROWS = R_U + 1 + N_FIT + N_FLARE
R_BREAK, R_GORGE = R_U + 5, 7                                      # where the lapel starts (below it the cloth is free) and where it meets the collar
R_VENT = ROWS - 1 - 21
LAP, N_LAP = 1.70, 5                                               # the vent's underlap: cm between its columns, their number
CUFF = 8                                                           # a sleeve's last rings, which are its cuff
K_CAP, N_SL = 9, 44                                                # a sleeve's rings: the cap, the arm
M = 2 * R_U + N_A                                                  # points round a sleeve
LV = 6                                                             # points across a lapel's or the collar's leaf
EASE, THICK, FACING = 2.4, 0.3, 1.6                                # ... FACING: cm of cloth turned in at an open edge
CAP = (1.0, 1.35)                                                  # cm the sleeve's head stands off the shoulder at least and at most
WAIST = (0.12, 0.20)                                               # how much of the body's waist the sides and the back follow (0: straight down from what is above; 0.45, 0 until the last round)
LAPEL = 9.2                                                        # its width at the notch
SLEEVE_EASE = (0.80, 1.50)                                         # cm between the arm and the sleeve at its top and at the cuff
# the simulation mesh: drawn rows from one of its rows to the next (some 4 cm), columns from one to the next in front and behind (2.6, 2, 3 until the second round: 1.4 cm across at the waist, and cloth that fine crumpled into
# small soft lumps in the Walk, as jersey does. About 3 to 4 cm either way it bends as heavy wool does, with a third fewer particles)
SIM_DOWN, SIM_FRONT, SIM_BACK = 3, 3, 5
FLAT = 6                                                           # columns of a front from its edge that hang flat
FLARE, FULL = 1.7, 0.16                                            # cm of hem per cm down from the hips; how much wider the fronts are cut than they lie (they fold)
NAMES = ["pelvis", "spine_01", "spine_02", "spine_03", "spine_04", "spine_05", "clavicle_l", "clavicle_r", "upperarm_l", "upperarm_r", "lowerarm_l", "lowerarm_r",
         "thigh_l", "thigh_r",
         # (a cuff goes with the forearm's twist and the wrist. On the forearm's bone alone it stayed behind when the hand was bent, 41 degrees at rest on
         # the man and the heavy body, and the back of the hand stood 1.3 cm through it)
         "lowerarm_twist_01_l", "lowerarm_twist_01_r", "lowerarm_twist_02_l", "lowerarm_twist_02_r", "hand_l", "hand_r"]
ARMS = [i for i, n in enumerate(NAMES) if n.startswith(("upperarm", "lowerarm", "hand"))]


def unit(v):
    return v / max(float(np.linalg.norm(v)), 1e-9)


def mirror(p):
    q = np.array(p, float)
    q[..., 0] = -q[..., 0]
    return q


def columns():
    h = np.concatenate([np.linspace(PHI[0], PHI[1], N_F + 1)[:-1], np.linspace(PHI[1], PHI[2], N_A + 1)[:-1], np.linspace(PHI[2], PHI[3], N_B + 1)])
    return np.radians(np.concatenate([h, 360.0 - h[::-1]]))


def bezier(ctrl, n=60):
    t = np.linspace(0.0, 1.0, n)[:, None, None]
    p = np.repeat(np.asarray(ctrl, float)[None], n, 0)
    while p.shape[1] > 1:
        p = p[:, :-1] * (1 - t) + p[:, 1:] * t
    return p[:, 0]


def resample(line, n):
    d = np.concatenate([[0], np.cumsum(np.linalg.norm(np.diff(line, axis=0), axis=1))])
    t = np.linspace(0, d[-1], n)
    return np.stack([np.interp(t, d, line[:, c]) for c in range(3)], 1)


def hull_radius(points, centre, angles):
    """How far a flat set of points' hull reaches from centre at each angle"""
    h = ConvexHull(points)
    n, b = h.equations[:, :2], h.equations[:, 2] + h.equations[:, :2] @ centre
    den = np.stack([np.cos(angles), np.sin(angles)], 1) @ n.T
    return np.where(den > 1e-9, -b[None] / np.maximum(den, 1e-9), np.inf).min(1)


# ---------------------------------------------------------------------------------------------------------------------
# The body

class Body:
    def __init__(self, kind, weights):
        self.kind, self.skin = kind, og.Skin(weights)
        marks = og.Landmarks(self.skin)
        base = marks.of(og.load_body(og.REFERENCE)[0])
        self.pos, self.tris = og.load_body(kind)
        self.head = og.load_body(kind, "face")
        self.marks = marks.of(self.pos)
        self.scale = (self.marks["armpit"] - self.marks["knee"]) / (base["armpit"] - base["knee"])
        self.fields = og.Fields(self.pos, self.tris, self.skin, self.marks, self.marks["knee"] - 18.0, self.head)
        self.top = float(self.pos[:, 2].max())
        s, p = self.skin, self.pos
        part = lambda starts: s.share(lambda n: n.startswith(starts) and n.endswith("_l"))
        up, lo, hand = part(("upperarm",)), part(("lowerarm",)), part(("hand", "wrist", "index_", "middle_", "ring_", "pinky_", "thumb_"))
        arm = up + lo + hand
        # (the left arm: the ring of skin where the trunk's weights hand over to the arm's is where a sleeve is set in; the right is its mirror)
        self.ring = p[(arm > 0.35) & (arm < 0.65) & (up > 0.2)]
        self.joints = [self.ring.mean(0), p[(up > 0.3) & (lo > 0.3)].mean(0), p[(lo > 0.3) & (hand > 0.3)].mean(0)]
        self.arm = p[(arm > 0.45) & (p[:, 0] > 0)]
        hp, ht = self.head
        skirt = (hp[:, 2] < self.top + 9.0) & (np.abs(hp[:, 0]) > 0.62 * self.joints[0][0])
        self.neck_z = float(hp[skirt, 2].max()) + 1.2 if skirt.any() else self.top + 4.0
        self.neck = og.slice_points(hp, ht, self.neck_z)
        self.neck_centre = self.neck[ConvexHull(self.neck).vertices].mean(0)
        self.meshes = [(p[t[:, 0]], p[t[:, 1]], p[t[:, 2]]) for p, t in ((self.pos, self.tris), self.head)]

    def surface_top(self, x, y, cap):
        """The skin's height under a point (the highest below cap)"""
        best = None
        for a, b, c in self.meshes:
            m = (np.minimum(np.minimum(a[:, 0], b[:, 0]), c[:, 0]) <= x) & (np.maximum(np.maximum(a[:, 0], b[:, 0]), c[:, 0]) >= x) \
                & (np.minimum(np.minimum(a[:, 1], b[:, 1]), c[:, 1]) <= y) & (np.maximum(np.maximum(a[:, 1], b[:, 1]), c[:, 1]) >= y)
            a, b, c = a[m], b[m], c[m]
            d = (b[:, 0] - a[:, 0]) * (c[:, 1] - a[:, 1]) - (c[:, 0] - a[:, 0]) * (b[:, 1] - a[:, 1])
            ok = np.abs(d) > 1e-12
            d = np.where(ok, d, 1.0)
            u = ((x - a[:, 0]) * (c[:, 1] - a[:, 1]) - (c[:, 0] - a[:, 0]) * (y - a[:, 1])) / d
            v = ((b[:, 0] - a[:, 0]) * (y - a[:, 1]) - (x - a[:, 0]) * (b[:, 1] - a[:, 1])) / d
            z = a[:, 2] + u * (b[:, 2] - a[:, 2]) + v * (c[:, 2] - a[:, 2])
            z = z[ok & (u >= 0) & (v >= 0) & (u + v <= 1) & (z < cap)]
            if len(z):
                best = float(z.max()) if best is None else max(best, float(z.max()))
        return best

    def lay(self, line, least, most, turns=12):
        """A line laid on the skin at a distance (its ends stay)"""
        p = np.array(line, float)
        for _ in range(turns):
            q = p.copy()
            q[1:-1] = 0.25 * p[:-2] + 0.5 * p[1:-1] + 0.25 * p[2:]
            q[1:-1] = self.fields.off_skin(q[1:-1], least, most, 0.6)
            p = q
        return p

    def iron(self, grid, least, most, turns=18, bridge=0.0):
        """A patch between its four edges (they stay) laid on the skin: least / most per row. bridge: it does not follow the hollow of the back, it stays so far (cm) off
        the trunk's hull there"""
        g = grid.copy()
        lo = np.repeat(np.asarray(least)[1:-1, None], g.shape[1] - 2, 1).ravel()
        hi = np.repeat(np.asarray(most)[1:-1, None], g.shape[1] - 2, 1).ravel()
        for _ in range(turns):
            q = g.copy()
            g[1:-1, 1:-1] = 0.5 * q[1:-1, 1:-1] + 0.125 * (q[:-2, 1:-1] + q[2:, 1:-1] + q[1:-1, :-2] + q[1:-1, 2:])
            g[1:-1, 1:-1] = self.fields.off_skin(g[1:-1, 1:-1].reshape(-1, 3), lo, hi, 0.5).reshape(g[1:-1, 1:-1].shape)
            if bridge > 0.0:
                p = g[1:-1, 1:-1].reshape(-1, 3)
                deep = np.maximum(bridge - self.fields.hull(p), 0.0) * smooth((self.top - 5.0 - p[:, 2]) / 5.0)
                g[1:-1, 1:-1, 1] -= deep.reshape(g[1:-1, 1:-1].shape[:2])
        return g


def coons(top, bottom, left, right):
    """A patch from its four edges (top and bottom by column, left and right by row)"""
    u = np.linspace(0, 1, len(top))[None, :, None]
    v = np.linspace(0, 1, len(left))[:, None, None]
    return (1 - v) * top[None] + v * bottom[None] + (1 - u) * left[:, None] + u * right[:, None] \
        - ((1 - u) * (1 - v) * top[0] + u * (1 - v) * top[-1] + (1 - u) * v * bottom[0] + u * v * bottom[-1])


# ---------------------------------------------------------------------------------------------------------------------
# The trunk

class Coat:
    """What the design gives: the trunk's sheet P rows x NC x 3 (NaN: no cloth) with its points' numbers, the sleeves, the revers"""


def spans(far, run, reach):
    """Per row the pairs of points about reach cm apart along it (nothing missing between)"""
    r, a, b = [], [], []
    for k in range(len(far)):
        to = np.searchsorted(far[k], far[k] + reach)
        c = np.arange(len(to))
        ok = (to < far.shape[1]) & (to > c + 1)
        c, to = c[ok], to[ok]
        ok = run[k, to] - run[k, c] == to - c
        r.append(np.full(int(ok.sum()), k)); a.append(c[ok]); b.append(to[ok])
    return np.concatenate(r), np.concatenate(a), np.concatenate(b)


def links_of(ids, W, T, bends=((3.0, 0.12), (6.0, 0.15), (10.0, 0.08)), tall_bends=((2, 0.10), (4, 0.15), (7, 0.15))):
    """The drape's links of a sheet: W / T the pattern's edge lengths along the rows / down the columns (the vent hangs closed: open, its two
    sides came to lie across each other)"""
    a, b, rest, k = [], [], [], []

    def add(x, y, r, s, ok):
        ok = ok & (x >= 0) & (y >= 0) & (x != y) & np.isfinite(r)
        a.append(x[ok]); b.append(y[ok]); rest.append(np.broadcast_to(r, x.shape)[ok]); k.append(np.full(int(ok.sum()), s))
    along = (ids[:, :-1] >= 0) & (ids[:, 1:] >= 0)
    add(ids[:, :-1], ids[:, 1:], W, 1.0, along)
    run = np.concatenate([np.zeros((len(ids), 1)), np.cumsum(along, 1)], 1)
    far = np.concatenate([np.zeros((len(ids), 1)), np.cumsum(np.nan_to_num(W), 1)], 1)
    # (wool: it does not fold narrower than about a hand; measured in cm, the columns are not all as wide)
    for reach, s in bends:
        r, c, d = spans(far, run, reach)
        add(ids[r, c], ids[r, d], 0.985 * (far[r, d] - far[r, c]), -s, np.ones(len(r), bool))
    down = (ids[:-1] >= 0) & (ids[1:] >= 0)
    add(ids[:-1], ids[1:], T, 1.0, down)
    run = np.concatenate([np.zeros((1, ids.shape[1])), np.cumsum(down, 0)])
    far = np.concatenate([np.zeros((1, ids.shape[1])), np.cumsum(np.nan_to_num(T), 0)])
    for n, s in tall_bends:
        add(ids[:-n], ids[n:], 0.985 * (far[n:] - far[:-n]), -s, (run[n:] - run[:-n]) == n)
    cell = along[:-1] & along[1:] & down[:, :-1] & down[:, 1:]
    skew = np.sqrt(T[:, :-1] ** 2 + W[:-1] * W[1:])
    add(ids[:-1, :-1], ids[1:, 1:], skew, 0.25, cell)
    add(ids[:-1, 1:], ids[1:, :-1], skew, 0.25, cell)
    return [np.concatenate(x) for x in (a, b, rest, k)]


def trunk(body):
    f, marks, s = body.fields, body.marks, body.scale
    phi = columns()
    a = np.pi / 2 - phi
    z0 = marks["armpit"] - 4.0 * s
    mid = f.ring(z0, 3.0, 0.0)
    centre = 3.0 + 0.5 * (mid[45] - mid[135])
    z_fit, z_hem = marks["hip"], marks["knee"] - 2.0 * s
    zs = np.concatenate([[z0], np.linspace(z0, z_fit, N_FIT + 1)[1:]])
    true = np.array([f.ring(z, centre, EASE, angles=a) for z in zs])
    true = 0.5 * (true + true[:, ::-1])
    # (hung, not wrapped: a ring goes in under the one above it only slowly; a coat is cut a little to the waist)
    hung = true.copy()
    for r in range(1, len(hung)):
        hung[r] = np.maximum(true[r], hung[r - 1] - 0.05)
    # (the fronts hang straight from the bust, the sides nearly so, as an overcoat's do; the waist is taken in behind, where the half belt gathers it. Taken in by almost half at the
    # sides too, it was a dress's waist with a skirt that stood off the hips)
    c = np.minimum(np.arange(NC), NC - 1 - np.arange(NC))
    rings = ndimage.gaussian_filter(true + (1.0 - WAIST[0] * smooth((c - 9.0) / 12.0) - WAIST[1] * smooth((c - A_B) / 14.0)) * (hung - true), (1.5, 1.5), mode="nearest")
    length, slope = (z_fit - z_hem) * 1.02, FLARE
    alpha = np.arcsin(min(slope / (2.0 * np.pi), 0.95))
    d = np.linspace(0.0, length, N_FLARE + 1)[1:]
    rng = np.random.default_rng(31)
    wave = sum(rng.uniform(0.6, 1.0) * np.cos(n * a + rng.uniform(0, 2 * np.pi)) for n in (5, 6, 7))
    wave /= np.abs(wave).max()
    R = np.concatenate([rings, rings[-1][None] + np.sin(alpha) * d[:, None] + 2.8 * wave[None] * smooth(d / length)[:, None]])
    Z = np.concatenate([zs, z_fit - np.cos(alpha) * d])
    P = np.full((ROWS, NC, 3), np.nan)
    P[R_U:] = np.stack([R * np.sin(phi), centre + R * np.cos(phi), np.repeat(Z[:, None], NC, 1)], 2)
    # (the fronts are begun as one soft fold beside the edge)
    c = np.minimum(np.arange(NC), NC - 1 - np.arange(NC))
    # (behind a flat strip as wide as a front's stiffening, 7 cm: begun at the edge, the fold turned the buttons on it edge-on)
    begun = 1.9 * np.sin(np.pi * np.clip((c - FLAT) / 11.0, 0, 1)) * smooth((np.arange(R_U, ROWS) - R_BREAK) / 14.0)[:, None]
    P[R_U:, :, 0] += begun * np.sin(phi)
    P[R_U:, :, 1] += begun * np.cos(phi)
    # (the armhole's floor is round: the rows dip at the side seams)
    m = np.minimum(np.abs(np.arange(NC) - SEAM), np.abs(np.arange(NC) - (NC - 1 - SEAM)))
    dip = 3.2 * s * np.sqrt(np.clip(1.0 - (m / (N_A / 2.0)) ** 2, 0, 1))
    for i in range(8):
        P[R_U + i, :, 2] -= (1.0 - smooth(i / 7.0)) * dip
    base = P[R_U]

    # ---- the yoke's edges (the left half; the right is its mirror)
    cap = body.top + 6.0
    c2 = body.neck_centre
    beta = np.radians(90.0 * (1.0 - np.arange(N_NECK + 1) / float(N_NECK)))          # from the left neck point round to the nape
    rho = hull_radius(body.neck, c2, beta - np.pi / 2) + 1.1
    neck = np.stack([c2[0] + rho * np.sin(beta), c2[1] - rho * np.cos(beta), np.zeros(len(beta))], 1)
    neck[-1, 0] = 0.12
    zn = np.array([body.surface_top(x, y, cap) or body.top for x, y, _ in neck]) + 1.0
    # (level across the nape)
    neck[:, 2] = ndimage.gaussian_filter1d(np.concatenate([zn, zn[-2::-1]]), 2.5, mode="nearest")[:len(zn)] + 0.5 * smooth(np.arange(N_NECK + 1) / float(N_NECK))
    point_n = neck[0]
    high = body.ring[np.argsort(-body.ring[:, 2])[:12]]
    xs, ys = high[:, 0].mean(), high[:, 1].mean()
    point_s = np.array([xs + 0.9, ys, (body.surface_top(xs, ys, cap) or body.top) + 1.1])
    crest = np.linspace(point_n, point_s, N_F + 1)
    zc = np.array([(body.surface_top(x, y, cap) or body.top) + 1.1 for x, y, _ in crest])
    zc[-1] = point_s[2]
    zc = ndimage.gaussian_filter1d(zc, 2.0, mode="nearest")
    crest[:, 2] = zc + (point_n[2] - zc[0]) * (1.0 - np.arange(N_F + 1) / float(N_F)) ** 3
    crest[0], crest[-1] = point_n, point_s
    height = point_s[2] - z0

    def armhole(corner, y_wide):
        ring = body.ring
        near = ring[np.abs(ring[:, 1] - y_wide) < 1.5]
        wide = np.array([near[:, 0].mean() + 1.0, y_wide + np.sign(y_wide - ys) * 1.6, z0 + 0.42 * height])
        upper = bezier([point_s, point_s + [0, 0.6 * (wide[1] - point_s[1]), -0.08 * height], wide + [0, 0, 0.5 * (point_s[2] - wide[2])], wide])
        lower = bezier([wide, wide - [0, 0, 0.4 * (wide[2] - corner[2])], corner + [0, 0, 0.4 * (wide[2] - corner[2])], corner])
        return resample(body.lay(resample(np.concatenate([upper, lower[1:]]), 40), 1.5, 2.3), R_U + 1)
    edge_af = armhole(base[A_F], body.ring[:, 1].max())
    edge_ab = armhole(base[A_B], body.ring[:, 1].min())
    drop = point_n[2] - z0
    front = bezier([point_n, point_n + [-0.2, 0.42 * (base[0, 1] - point_n[1]), -0.10 * drop], [base[0, 0], base[0, 1] - 1.5, z0 + 0.5 * drop], base[0]])
    edge_front = resample(body.lay(resample(front, 40), 1.5, 2.1), R_U + 1)
    # (its own line down the back is the straight one from the shoulder blades' height, not the spine's)
    edge_back = resample(body.lay(np.linspace(neck[-1], base[CB], 40), 1.8, 2.6), R_U + 1)
    k = np.arange(R_U + 1)
    least = 1.15 + (1.8 - 1.15) * smooth(k / 6.0)
    most = least + 0.5 + 3.0 * smooth((k - 2) / 10.0)
    yoke_f = body.iron(coons(crest, base[:A_F + 1], edge_front, edge_af), least, most)
    top_b = np.concatenate([crest[::-1], neck[1:]])
    # (the back in one piece from armhole to armhole)
    half = coons(top_b, base[A_B:CB + 1], edge_ab, edge_back)
    whole = body.iron(np.concatenate([half, mirror(half)[:, ::-1]], 1), least, most + 2.5, 30, bridge=1.7)
    yoke_b = 0.5 * (whole[:, :half.shape[1]] + mirror(whole[:, ::-1])[:, :half.shape[1]])
    yoke_b[:, -1, 0] = half[:, -1, 0]
    P[:R_U, :A_F + 1] = yoke_f[:R_U]
    P[:R_U, A_B:CB + 1] = yoke_b[:R_U]
    P[:R_U, HALF:] = mirror(P[:R_U, HALF - 1::-1])
    # (the yoke lies nearer to the body than the ring it ends in: half a centimetre's step at their seam, which the front's edge and so the lapel's roll showed as a kink. Smoothed down the columns)
    row = np.arange(ROWS)
    for c in [c for c in range(NC) if np.isfinite(P[:, c, 0]).all()]:
        side = min(c, NC - 1 - c)
        soft = ndimage.gaussian_filter1d(P[:, c], 2.2, axis=0, mode="nearest")
        w = 0.9 * np.exp(-((row - R_U) / 4.0) ** 2)
        if side < 8:
            # (the front's edge, the line the lapel rolls on: more, from the gorge to under the break)
            w = np.maximum(w, 0.9 * (1.0 - smooth(side / 8.0)) * smooth((row - 2) / 4.0) * (1.0 - smooth((row - R_BREAK - 4) / 6.0)))
            soft = soft + (1.0 - smooth(side / 8.0)) * (ndimage.gaussian_filter1d(P[:, c], 3.2, axis=0, mode="nearest") - soft)
        P[:, c] += w[:, None] * (soft - P[:, c])
    P[1:R_BREAK + 8][have_all(P[1:R_BREAK + 8])] = f.off_skin(P[1:R_BREAK + 8][have_all(P[1:R_BREAK + 8])], 1.1)
    # (down to the vent the back's two halves are one line of points: a hair apart, the strip between them turned over where they crossed and was shaded black)
    middle = 0.5 * (P[:R_VENT + 1, CB] + P[:R_VENT + 1, CB + 1]) * np.array([0.0, 1.0, 1.0])
    P[:R_VENT + 1, CB] = P[:R_VENT + 1, CB + 1] = middle

    ids = np.where(np.isnan(P[:, :, 0]), -1, 0)
    ids[ids == 0] = np.arange(int((ids == 0).sum()))
    # (the shoulder seam: the front's and the back's crest are one line of points)
    for j in range(N_F + 1):
        ids[0, NP_B - j] = ids[0, j]
        ids[0, NC - 1 - NP_B + j] = ids[0, NC - 1 - j]
    ids[:R_VENT + 1, CB + 1] = ids[:R_VENT + 1, CB]
    have = ids >= 0
    ids[have] = np.unique(ids[have], return_inverse=True)[1]

    # ---- the pattern's lengths, and the drape of what hangs
    W = np.linalg.norm(P[:, 1:] - P[:, :-1], axis=2)
    T = np.linalg.norm(P[1:] - P[:-1], axis=2)
    last = R_U + N_FIT
    round_it = np.nansum(W[last]) * 360.0 / (360.0 - 2.0 * PHI[0])
    dd = np.linspace(0.0, length, 400)
    grown = np.concatenate([[0], np.cumsum(slope * smooth(dd[1:] / (15.0 * s)) * (dd[1] - dd[0]))])
    W[last + 1:] = W[last][None] * (1.0 + np.interp(d, dd, grown) / round_it)[:, None]
    c = np.minimum(np.arange(NC - 1), NC - 2 - np.arange(NC - 1))
    full = smooth((c - FLAT + 2.0) / 3.0) * (1.0 - smooth((c - FLAT - 6.0) / 8.0))
    W = np.where(np.isfinite(W), W * (1.0 + FULL * full[None] * smooth((np.arange(ROWS) - R_BREAK) / 16.0)[:, None]), W)
    T[last:] = length / N_FLARE
    held = np.zeros(P.shape[:2], bool)
    held[:R_BREAK] = True
    flat = np.zeros((int(ids.max()) + 1, 3))
    flat[ids[have]] = P[have]
    fixed = np.zeros(len(flat), bool)
    fixed[ids[have & held]] = True
    out = og.drape(flat, fixed, links_of(ids, W, T), f.solid, 1.6)
    loose = ~fixed
    out[loose] = f.off_skin(out[loose], 1.4)
    # (what is free leaves the held part without a step)
    lead = np.repeat(smooth((np.arange(ROWS) - R_BREAK) / 8.0)[:, None], NC, 1)[have]
    out = f.off_skin(flat[ids[have]] + lead[:, None] * (out[ids[have]] - flat[ids[have]]), 1.1)
    P[have] = out
    c = Coat()
    # (the half belt gathers the back: two soft pleats come out from under it and are gone a hand and a half further down. Drawn cloth only: the simulation mesh is the plain back, whose points
    # stand wider apart than a pleat is wide)
    under_belt = (marks["waist"] - 1.0 * s - P[:, :, 2]) / s
    u = np.abs(P[:, :, 0]) / s - 0.05 * np.maximum(under_belt, 0.0)
    pleat = 0.60 * np.exp(-((u - 5.0) / 1.15) ** 2) - 0.50 * np.exp(-((u - 6.9) / 0.75) ** 2) - 0.20 * np.exp(-((u - 3.0) / 1.0) ** 2)
    pleat *= smooth(under_belt / 5.0) * (1.0 - smooth((under_belt - 6.0) / 16.0))
    pleat[:, :A_B], pleat[:, NC - A_B:] = 0.0, 0.0
    c.fold = np.nan_to_num(pleat)[..., None] * np.nan_to_num(grid_normals(P))
    P[have] += c.fold[have]
    c.lap = lap_vent(P, centre)
    c.P, c.ids, c.W, c.T, c.centre, c.neck_centre = P, ids, W, T, centre, c2
    c.tall = np.array([np.nanmean(T[r]) for r in range(ROWS - 1)] + [0.0])
    return c


def have_all(P):
    return np.isfinite(P[..., 0])


def lap_vent(P, centre):
    """The vent as a tailor makes it: from its top down the left half laps a little over the right, and the right goes on under it. Gives that underlap, the vent's rows x N_LAP
    (its first column the right half's edge). The layers keep 8 mm apart: a vertex is bound to the simulation's triangle next to it"""
    n = 9
    t = smooth(np.arange(ROWS - R_VENT) / 6.0)[:, None]
    left, right = P[R_VENT:, CB - n + 1:CB + 1][:, ::-1].copy(), P[R_VENT:, CB + 1:CB + 1 + n].copy()                  # from the edge away
    line = 0.5 * (left[:, 0] + right[:, 0])
    line[1:] = ndimage.gaussian_filter1d(line, 2.0, axis=0, mode="nearest")[1:]
    e = (left[:, 3] - right[:, 3]) * np.array([1.0, 1.0, 0.0])
    e /= np.maximum(np.linalg.norm(e, axis=1, keepdims=True), 1e-6)
    out = np.stack([e[:, 1], -e[:, 0], np.zeros(len(e))], 1)
    out *= np.sign(np.einsum("ij,ij->i", out, line - np.array([0.0, centre, 0.0]) * np.array([1.0, 1.0, 0.0])))[:, None]
    w = (1.0 - smooth(np.arange(n) / 6.0))[None, :, None]
    left += w * (line + t * (0.4 * out - 0.6 * e) - left[:, 0])[:, None]
    right += w * (line - t * 0.4 * out - right[:, 0])[:, None]
    P[R_VENT:, CB - n + 1:CB + 1], P[R_VENT:, CB + 1:CB + 1 + n] = left[:, ::-1], right
    lap = np.zeros((len(t), N_LAP, 3))
    lap[:, 0] = right[:, 0]
    # (it lies along as much of the left half as it is wide: along the nine columns moved above, 3.3 to 4.4 cm on a narrow body, its outer columns fell on one place, and in the Run its edge was a saw's)
    left = P[R_VENT:, CB - 23:CB + 1][:, ::-1]
    for r in range(len(t)):
        run = np.concatenate([[0], np.cumsum(np.linalg.norm(np.diff(left[r], axis=0), axis=1))])
        for j in range(1, N_LAP):
            at = LAP * j + 0.6 * t[r, 0]
            lap[r, j] = [np.interp(at, run, left[r, :, i]) for i in range(3)] - (0.45 + 0.35 * t[r, 0]) * out[r]
    return lap


def grid_normals(P):
    """The sheet's normals (outwards: its columns go to the wearer's left in front, its rows down)"""
    def slope(axis):
        fwd = np.full_like(P, np.nan)
        bck = np.full_like(P, np.nan)
        step = np.diff(P, axis=axis)
        if axis == 1:
            fwd[:, :-1], bck[:, 1:] = step, step
        else:
            fwd[:-1], bck[1:] = step, step
        return np.where(np.isnan(fwd), bck, np.where(np.isnan(bck), fwd, 0.5 * (fwd + bck)))
    n = np.cross(slope(1), slope(0))
    return n / np.maximum(np.linalg.norm(n, axis=2, keepdims=True), 1e-9)


# ---------------------------------------------------------------------------------------------------------------------
# The sleeves

def armhole_loop(grid, side):
    """The armhole's points round: from the shoulder point down the front edge, along the floor, up the back edge (side 0 left, 1 right)"""
    col = (lambda c: c) if side == 0 else (lambda c: NC - 1 - c)
    return np.array([grid[k, col(A_F)] for k in range(R_U + 1)] + [grid[R_U, col(c)] for c in range(A_F + 1, A_B)] + [grid[k, col(A_B)] for k in range(R_U, 0, -1)])


def drape_sleeve(body, rings):
    """The sleeve cut a little longer than the arm and hung on it (turned so that the arm hangs, as it mostly will): it lies on the arm's upper side and creases"""
    s, p = body.scale, body.pos
    turn = np.radians(28.0)
    R = np.array([[np.cos(turn), 0, np.sin(turn)], [0, 1, 0], [-np.sin(turn), 0, np.cos(turn)]])
    n_body = og.vertex_normals(body.pos, body.tris)
    mine = (body.skin.arm > 0.2) & (p[:, 0] > 0)
    q, n = p[mine] @ R.T, n_body[mine] @ R.T
    G = rings @ R.T
    lo, hi = G.reshape(-1, 3).min(0) - 5.0, G.reshape(-1, 3).max(0) + 5.0
    axes = [np.arange(a, b, og.VOXEL) for a, b in zip(lo, hi)]
    grid = np.stack(np.meshgrid(*axes, indexing="ij"), -1)
    d, i = cKDTree(q).query(grid.reshape(-1, 3), k=3, workers=2)
    w = 1.0 / (d + 0.1)
    w /= w.sum(1, keepdims=True)
    h = (np.einsum("ijk,ijk->ij", grid.reshape(-1, 1, 3) - q[i], n[i]) * w).sum(1)
    h = np.where(h > 0, d[:, 0], -d[:, 0])
    field = og.RegularGridInterpolator(axes, ndimage.gaussian_filter(h.reshape(grid.shape[:3]), 1.0), bounds_error=False, fill_value=20.0)
    closed = np.concatenate([np.arange(M), np.arange(12)])
    ids = np.arange(rings.shape[0] * M).reshape(-1, M)[:, closed]
    X = G[:, closed]
    W, T = np.linalg.norm(np.diff(X, axis=1), axis=2), np.linalg.norm(np.diff(X, axis=0), axis=2)
    # (hardly longer than the arm: 4.5 % of length to spare fell into rings round the whole arm, a padded tube)
    T[K_CAP - 2:] *= 1.008
    T[:, 6:46] = 0.5 * T[:, 6:46] + 0.5 * T.mean(1, keepdims=True)
    links = links_of(ids, W, T, ((3.0, 0.12), (6.0, 0.16)), ((2, 0.10), (3, 0.12)))
    held = np.zeros(rings.shape[:2], bool)
    held[:2] = True
    rng = np.random.default_rng(5)
    start = G.reshape(-1, 3) + 0.05 * rng.normal(size=(rings.shape[0] * M, 3)) * ~held.reshape(-1, 1)
    out = og.drape(start, held.ravel(), links, field, 1.25, steps=700, iters=16) @ R
    out = out.reshape(rings.shape)
    for _ in range(6):
        q = out.copy()
        out[2:-1] = 0.5 * q[2:-1] + 0.125 * (q[1:-2] + q[3:] + np.roll(q[2:-1], 1, 1) + np.roll(q[2:-1], -1, 1))
        # (the cuff's edge with it: left as the drape made it, it stood out like a trumpet's and in small ribs)
        out[-1] = 0.5 * (2.0 * out[-2] - out[-3]) + 0.25 * (np.roll(q[-1], 1, 0) + np.roll(q[-1], -1, 0))
    out[2:] = body.fields.off_skin(out[2:].reshape(-1, 3), 0.8).reshape(out[2:].shape)
    return out


# the folds a worn sleeve keeps: where on the way down (cm from the elbow, up negative), how far they climb per radian round the arm, where round it they are deepest (radians from the bend
# of the elbow towards the arm's outer side), how high, how wide along and round. Four in the bend, slanting against each other and gone on the outer side; two drag lines that come out of the
# armpit and run down across the front; a slight stack over the cuff. The left arm's are not the right arm's
FOLDS = (((-5.0, -1.8, 0.35, 0.72, 1.30, 1.15), (-1.5, 1.3, -0.25, 0.95, 1.20, 1.10), (2.0, -1.1, 0.30, 0.85, 1.15, 1.05), (5.8, 2.0, 0.50, 0.52, 1.40, 1.10),
          (-10.6, 4.6, -0.75, 0.42, 1.35, 0.95), (-14.6, 5.0, -0.90, 0.36, 1.35, 0.90), (15.0, 1.2, 0.80, 0.30, 1.30, 1.50), (18.2, -1.0, 1.40, 0.26, 1.20, 1.50)),
         ((-3.7, 1.7, -0.35, 0.84, 1.30, 1.10), (0.2, -1.3, 0.30, 0.95, 1.20, 1.10), (3.9, 1.6, -0.20, 0.70, 1.20, 1.05), (7.8, -2.0, -0.30, 0.42, 1.45, 1.10),
          (-9.4, 4.8, -0.70, 0.42, 1.35, 0.95), (-13.6, 5.0, -0.85, 0.36, 1.35, 0.90), (13.8, -1.2, 0.60, 0.30, 1.30, 1.50), (17.4, 1.1, 1.20, 0.26, 1.20, 1.50)))


def creases(body, rings, side):
    """The folds a worn sleeve keeps (FOLDS), and a slight slanting one over the wrist"""
    s = body.scale
    j0, j1, j2 = body.joints
    d1, d2 = unit(j1 - j0), unit(j2 - j1)
    elbow, wrist = np.linalg.norm(j1 - j0), np.linalg.norm(j1 - j0) + np.linalg.norm(j2 - j1)
    mid = rings.mean(1)
    along = np.where((mid - j1) @ d1 < 0, elbow + (mid - j1) @ d1, elbow + (mid - j1) @ d2)
    n = np.cross(np.roll(rings, -1, 1) - np.roll(rings, 1, 1), np.gradient(rings, axis=0))
    n /= np.maximum(np.linalg.norm(n, axis=2, keepdims=True), 1e-9)
    n *= np.sign(np.einsum("ijk,ijk->i", n, rings - mid[:, None]))[:, None, None]
    move = np.zeros(rings.shape[:2])
    for k in range(K_CAP + 2, len(rings)):
        d = d1 if along[k] < elbow else d2
        # (the bend is on the side the forearm comes up to: the front)
        e_f = unit(np.array([0.0, 1.0, 0.0]) - d[1] * d)
        e_t = np.cross(d, e_f)
        r = rings[k] - mid[k]
        phi = np.arctan2(r @ e_t, r @ e_f)
        for at, climb, middle, high, wide, round_ in FOLDS[side]:
            x = (along[k] - elbow - at * s - climb * s * phi) / (wide * s)
            there = np.exp(-((phi - middle) / round_) ** 2)
            # (a rounded ridge with a narrow valley over it, a shallow one under it: with two soft troughs alike the sleeve looked dented, not folded)
            move[k] += high * there * (np.exp(-x ** 2) - 0.95 * np.exp(-((x + 1.45) / 0.60) ** 2) - 0.30 * np.exp(-((x - 1.8) / 0.9) ** 2))
        x = (along[k] - wrist + 6.0 * s - (1.5 if side else -1.5) * s * phi) / (1.6 * s)
        move[k] += 0.16 * np.exp(-x ** 2) * np.exp(-((phi - 0.3) / 1.0) ** 2)
    out = rings + move[..., None] * n
    out[K_CAP + 2:] = body.fields.off_skin(out[K_CAP + 2:].reshape(-1, 3), 0.7).reshape(out[K_CAP + 2:].shape)
    # (the cuff goes on as wide as the sleeve is over the wrist: kept off the ball of the thumb point by point it had a bump there, and an edge like a trumpet's)
    even = lambda r: np.fft.irfft(np.fft.rfft(r, axis=-1) * (np.arange(M // 2 + 1) < 3), M, axis=-1)
    centre = out.mean(1, keepdims=True)
    far = np.linalg.norm(out - centre, axis=2)
    most = even(far[-CUFF - 3:-CUFF].mean(0))
    for i in range(CUFF):
        k = len(out) - CUFF + i
        t = float(smooth((i + 1.0) / 4.0))
        want = far[k] * (1.0 - t) + t * np.clip(even(far[k]), most, most + 0.25 * s)
        out[k] = centre[k] + (out[k] - centre[k]) * (want / np.maximum(far[k], 1e-6))[:, None]
    return out


def set_in(body, coat):
    """The sleeves put into the armholes: the seam finds its place between the yoke and the sleeve's cap (no peak at the shoulder), then the cap's head stands a little
    over the seam, as wadding and ease make it. The trunk's edge moves with it"""
    P = coat.P
    rings = sleeve(body, armhole_loop(P, 0))
    inner = [(k, A_F - 1) for k in range(R_U + 1)] + [(R_U + 1, c) for c in range(A_F + 1, A_B)] + [(k, A_B + 1) for k in range(R_U, 0, -1)]
    at = [(k, A_F) for k in range(R_U + 1)] + [(R_U, c) for c in range(A_F + 1, A_B)] + [(k, A_B) for k in range(R_U, 0, -1)]
    ir, ic = np.array(inner).T
    r, c = np.array(at).T
    for _ in range(10):
        loop = rings[0]
        new = 0.4 * loop + 0.2 * P[ir, ic] + 0.2 * rings[1] + 0.1 * (np.roll(loop, 1, 0) + np.roll(loop, -1, 0))
        rings[0] = body.fields.off_skin(new, 1.2)
        P[r, c] = rings[0]
        P[0, NP_B - N_F] = rings[0, 0]
        mean = 0.25 * (rings[:4] + rings[2:6] + np.roll(rings[1:5], 1, 1) + np.roll(rings[1:5], -1, 1))
        rings[1:5] = body.fields.off_skin((0.6 * rings[1:5] + 0.4 * mean).reshape(-1, 3), CAP[0], CAP[1] + 0.15, 0.8).reshape(mean.shape)
    n = np.cross(np.roll(rings, -1, 1) - np.roll(rings, 1, 1), np.gradient(rings, axis=0))
    n /= np.maximum(np.linalg.norm(n, axis=2, keepdims=True), 1e-9)
    if (n[K_CAP + 4] * (rings[K_CAP + 4] - rings[K_CAP + 4].mean(0))).sum() < 0:
        n = -n
    upper = smooth(1.4 - np.minimum(np.arange(M), M - np.arange(M)) / 11.0)[:, None]
    # (barely: 2 mm of it over the seam, with the seam's own groove, read as a second shell laid over the coat)
    rings[1] += 0.06 * upper * n[1]
    rings[2] += 0.05 * upper * n[2]
    P[:R_U + 1, NC - 1 - A_F] = mirror(P[:R_U + 1, A_F])
    P[:R_U + 1, NC - 1 - A_B] = mirror(P[:R_U + 1, A_B])
    P[R_U, NC - 1 - A_B:NC - A_F] = mirror(P[R_U, A_F:A_B + 1])[::-1]
    return rings


def sleeve(body, loop):
    """The left sleeve's rings x M x 3 from the armhole's loop to the wrist"""
    s = body.scale
    j0, j1, j2 = body.joints
    d1, d2 = unit(j1 - j0), unit(j2 - j1)
    bend = 6.0 * s
    line = np.concatenate([np.linspace(j0, j1 - bend * d1, 30)[:-1], bezier([j1 - bend * d1, j1, j1 + bend * d2], 30)[:-1], np.linspace(j1 + bend * d2, j2 + 6.0 * s * d2, 40)])
    arc = np.concatenate([[0], np.cumsum(np.linalg.norm(np.diff(line, axis=0), axis=1))])
    end = np.linalg.norm(j1 - j0) + np.linalg.norm(j2 - j1) + 1.4 * s
    wrist = np.linalg.norm(j1 - j0) + np.linalg.norm(j2 - j1) - 3.0 * s
    # (its rings closer together at the elbow, where the folds are)
    dense = np.linspace(14.0 * s, end, 400)
    share = 1.0 + 1.0 * np.exp(-((dense - np.linalg.norm(j1 - j0)) / (7.0 * s)) ** 2) + 0.35 * smooth((dense - end + 12.0 * s) / (5.0 * s))
    share = np.concatenate([[0.0], np.cumsum(0.5 * (share[1:] + share[:-1]))])
    stations = np.interp(np.linspace(0.0, share[-1], N_SL), share, dense)
    c0 = loop.mean(0)
    e_up = loop[0] - c0
    e_up[1] = 0.0
    e_up = unit(e_up)
    lie = np.unwrap(np.arctan2((loop - c0) @ np.array([0.0, 1.0, 0.0]), (loop - c0) @ e_up))
    lie -= lie[0]
    if lie[-1] < 0:
        lie = -lie
    even = 2.0 * np.pi * np.arange(M) / M
    rings = np.zeros((K_CAP + N_SL, M, 3))
    rings[0] = loop
    radius, centres, frames, eases = [], [], [], []
    for t in stations:
        c = np.array([np.interp(t, arc, line[:, i]) for i in range(3)])
        tangent = unit(np.array([np.interp(t + 0.5, arc, line[:, i]) - np.interp(t - 0.5, arc, line[:, i]) for i in range(3)]))
        e_f = unit(np.array([0.0, 1.0, 0.0]) - tangent[1] * tangent)
        e_t = np.cross(tangent, e_f)
        # (the hand is none of its business: past the wrist the wrist's section)
        cs = c - max(t - wrist, 0.0) * tangent
        slab = body.arm[np.abs((body.arm - cs) @ tangent) < 1.6 * s]
        flat = np.stack([(slab - cs) @ e_f, (slab - cs) @ e_t], 1)
        middle = flat[ConvexHull(flat).vertices].mean(0)
        k = len(radius)
        turn = lie + (even - lie) * smooth((K_CAP + k) / 16.0)
        radius.append(hull_radius(flat, middle, np.pi / 2 - turn))
        centres.append(c + middle[0] * e_f + middle[1] * e_t)
        frames.append((tangent, e_f, e_t, turn))
        # (a hand slimmer than at first, 1.35 to 1.7: over the arm it stood out like padding)
        # (its fullest place is the biceps, a hand's breadth over the elbow)
        down = (t - stations[0]) / (stations[-1] - stations[0])
        eases.append(SLEEVE_EASE[0] + (SLEEVE_EASE[1] - SLEEVE_EASE[0]) * down + 0.30 * np.exp(-((down - 0.22) / 0.14) ** 2))
    radius = ndimage.gaussian_filter(np.array(radius), (1.2, 2.0), mode=("nearest", "wrap"))
    for k in range(N_SL):
        tangent, e_f, e_t, turn = frames[k]
        ease = eases[k]
        # (it hangs on the arm's upper side)
        fall = unit(np.array([0.0, 0.0, -1.0]) + tangent[2] * tangent)
        rings[K_CAP + k] = centres[k] + (radius[k] + ease)[:, None] * (np.sin(turn)[:, None] * e_f + np.cos(turn)[:, None] * e_t) + 0.5 * ease * fall
    for k in range(1, K_CAP):
        rings[k] = loop + (rings[K_CAP] - loop) * (k / float(K_CAP))
    # (the cap laid on the shoulder)
    for _ in range(16):
        q = rings[:K_CAP + 3].copy()
        mean = 0.25 * (q[:-2] + q[2:] + np.roll(q[1:-1], 1, 1) + np.roll(q[1:-1], -1, 1))
        new = 0.5 * q[1:-1] + 0.5 * mean
        # (it falls straight from the shoulder's point: up to 2.3 cm off the arm here, 2.9 as worn, it swelled out under the seam like a puffed sleeve)
        rings[1:K_CAP + 2] = body.fields.off_skin(new.reshape(-1, 3), CAP[0], CAP[1], 0.8).reshape(new.shape)
    return rings


# ---------------------------------------------------------------------------------------------------------------------
# The revers: the lapels and the collar, lying on the trunk

def bil(G, rf, cf):
    r0, c0 = int(np.clip(np.floor(rf), 0, G.shape[0] - 2)), int(np.clip(np.floor(cf), 0, G.shape[1] - 2))
    if np.isnan(G[r0:r0 + 2, c0 + 1]).any() and c0 > 0:       # (at an armhole's edge)
        c0 -= 1
    fr, fc = rf - r0, min(cf - c0, 1.0)
    return (G[r0, c0] * (1 - fc) + G[r0, c0 + 1] * fc) * (1 - fr) + (G[r0 + 1, c0] * (1 - fc) + G[r0 + 1, c0 + 1] * fc) * fr


def walked(line, dist, most=0.45):
    """How many of its points (a fraction) lie within dist cm of a line's first, no further than most of its length"""
    d = np.concatenate([[0.0], np.cumsum(np.linalg.norm(np.diff(line, axis=0), axis=1))])
    return float(np.interp(min(dist, most * d[-1]), d, np.arange(len(d))))


def march(P, Nr, r, c, psi, dist, sign):
    """The trunk's surface dist cm from (r, c): along its row (sign: towards which columns), turned psi towards the rows below. The point and the normal"""
    rf, cf, done = float(r), float(c), 0.0
    while done < dist - 1e-9:
        h = min(0.4, dist - done)
        r0, c0 = int(np.clip(np.floor(rf), 0, P.shape[0] - 2)), int(np.clip(np.floor(cf), 0, P.shape[1] - 2))
        wide, tall = np.linalg.norm(P[r0, c0 + 1] - P[r0, c0]), np.linalg.norm(P[r0 + 1, c0] - P[r0, c0])
        if not (np.isfinite(wide) and np.isfinite(tall)):
            break
        cf += sign * h * np.cos(psi) / max(wide, 1e-3)
        rf += h * np.sin(psi) / max(tall, 1e-3)
        done += h
    return bil(P, rf, cf), unit(bil(Nr, rf, cf))


def lift_of(d, reach, high):
    """How far the leaf lies over the trunk, d cm from where it comes down onto it from a roll high cm thick"""
    return 0.5 + (high - 0.5) * np.exp(-d / 1.3) + 0.12 * (d / max(reach, 1.0)) ** 2


def trunk_points(coat):
    """Points close together over the trunk's cloth and which way it faces there; none in the vent's opening"""
    P = coat.P
    Nr = grid_normals(P)
    rows, cols = np.meshgrid(np.arange(0.0, P.shape[0] - 1 + 1e-6, 0.25), np.arange(0.0, P.shape[1] - 1 + 1e-6, 0.25), indexing="ij")
    at = np.stack([rows.ravel(), cols.ravel()])
    ground = np.stack([ndimage.map_coordinates(P[..., k], at, order=1) for k in range(3)], 1)
    up = np.stack([ndimage.map_coordinates(Nr[..., k], at, order=1) for k in range(3)], 1)
    real = np.isfinite(ground).all(1) & np.isfinite(up).all(1) & ~((at[0] >= R_VENT) & (at[1] > CB) & (at[1] < CB + 1))
    return ground[real], up[real] / np.maximum(np.linalg.norm(up[real], axis=1, keepdims=True), 1e-9)


def seated(P, Nr, leaf, need):
    """A leaf (stations x points) that lies on the trunk everywhere: a point less than need[j] cm over the cloth under it is lifted there, its neighbours with it, so that the
    leaf stays one smooth sheet (each by itself, the points beside the neck came out in teeth: the nearest cloth is now the shoulder's, now the seam's)"""
    rows, cols = np.meshgrid(np.arange(0.0, 60.0, 0.25), np.arange(0.0, P.shape[1] - 1 + 1e-6, 0.25), indexing="ij")
    at = np.stack([rows.ravel(), cols.ravel()])
    ground = np.stack([ndimage.map_coordinates(P[..., k], at, order=1) for k in range(3)], 1)
    up = np.stack([ndimage.map_coordinates(Nr[..., k], at, order=1) for k in range(3)], 1)
    real = np.isfinite(ground).all(1) & np.isfinite(up).all(1)
    seam = at[0][real] < 0.5
    ground, up = ground[real], up[real] / np.maximum(np.linalg.norm(up[real], axis=1, keepdims=True), 1e-9)
    tree = cKDTree(ground)
    out = leaf.copy()
    for _ in range(3):
        _, near = tree.query(out.reshape(-1, 3))
        short = np.maximum(np.tile(need, len(out)) - ((out.reshape(-1, 3) - ground[near]) * up[near]).sum(1), 0.0).reshape(out.shape[:2])
        # (between the neck and the seam there is no cloth under it)
        short[seam[near].reshape(short.shape)] = 0.0
        short = ndimage.gaussian_filter(ndimage.maximum_filter(np.minimum(short, 1.2), (3, 3), mode="nearest"), (1.4, 0.8), mode="nearest")
        way = ndimage.gaussian_filter(up[near].reshape(out.shape), (2.0, 1.2, 0.0), mode="nearest")
        out += short[..., None] * way / np.maximum(np.linalg.norm(way, axis=2, keepdims=True), 1e-9)
    return out


def roll(b, u, o, h, ring):
    """A fold's section: from the seam b up the stand (h cm along u) and round (radius ring) to the leaf's side o. Mid stand, its top, three points round, the end"""
    c = b + h * u + ring * o
    return [b + 0.5 * h * u, b + h * u] + [c + ring * (-o * np.cos(t) + u * np.sin(t)) for t in np.radians([50.0, 100.0, 150.0])] + [c + ring * o]


def revers(body, coat):
    """The left lapel (stations x 4+LV: the roll line, the roll, the leaf) and the collar's left half (stations x 6+LV: the seam, the stand, the fold, the leaf), each
    station with the trunk's point it is sewn to (row, column)"""
    s, P = body.scale, coat.P
    Nr = grid_normals(P)
    psi = np.radians(18.0)
    lapel, lapel_at = [], []

    def across(r, c, turn, sign):
        p, _ = march(P, Nr, r, c, turn, 0.6, sign)
        n = unit(Nr[r, c])
        t = p - P[r, c]
        return n, unit(t - (t @ n) * n)
    # (it ends well before the armhole)
    room = min(float(np.nansum(np.linalg.norm(np.diff(P[r, :A_F + 1], axis=0), axis=1))) for r in range(R_GORGE, R_GORGE + 4))
    widest = min(LAPEL * s, room - 2.5)
    for r in range(R_GORGE, R_BREAK + 1):
        # (it leaves the front's edge along it and flat on it: cut off a centimetre wide and standing 0.7 cm high, its end stuck out over the top button)
        up = (R_BREAK - r) / float(R_BREAK - R_GORGE)
        reach = widest * up ** 0.8 * smooth(up / 0.24)
        low = 0.25 + 0.75 * smooth(reach / 2.5)
        b = P[r, 0]
        n, t = across(r, 0, psi, +1)
        ring = 0.50 * min(1.0, reach / 3.0) + 0.04
        row = [b] + roll(b, -t, n, 0.0, ring)[2:5]
        for j in range(1, LV + 1):
            d = reach * j / LV
            p, m = march(P, Nr, r, 0, psi, d, +1)
            # (it rolls over, it is not pressed: 5 mm of air behind the first third of it)
            belly = 0.55 * np.exp(-((d - 1.6) / 1.9) ** 2) * smooth((reach - 2.0) / 3.0)
            row.append(p + (low * lift_of(d, reach, 2.0 * ring) + belly) * (m if reach > 1.0 else n))
        lapel.append(row)
        lapel_at.append((r, 0))
    lapel = np.array(lapel)
    soft = ndimage.gaussian_filter1d(lapel, 1.1, axis=0, mode="nearest")
    lapel[2:-3, 4:] = soft[2:-3, 4:]
    # (it stands highest behind and comes down round the neck to the lapel: 3 cm all round, it stood up beside the neck in a corner)
    stand, behind = 2.5 * s, 4.2 * s
    stations = [((r, 0), psi * smooth(r / float(R_GORGE)), +1, stand * smooth((R_GORGE - r) / (0.95 * R_GORGE)),
                 float(np.interp(R_GORGE - r, [0, 1, 3, R_GORGE], [0.58 * widest, 0.80 * widest, 0.80 * widest, 7.0 * s]))) for r in range(R_GORGE, -1, -1)]
    stations += [((0, NP_B), np.radians(t), -1, stand, 7.0 * s) for t in (22.5, 45.0, 67.5)]
    back = lambda c: smooth((c - NP_B) / float(N_NECK))
    stations += [((0, c), np.pi / 2, -1, stand + (behind - stand) * back(c), (7.0 - 0.5 * back(c)) * s) for c in range(NP_B, CB + 1)]
    collar, collar_at = [], []
    for (r, c), turn, sign, h, fall in stations:
        b, ring = P[r, c], 0.46
        n, t = across(r, c, turn, sign)
        inward = unit(np.array([-b[0], coat.neck_centre[1] - b[1], 0.0]))
        k = smooth(min(h / stand, 1.0))
        u = unit((1 - k) * -t + k * (0.22 * inward + np.array([0.0, 0.0, 0.97])))
        out = unit((1 - k) * n + k * unit(t * np.array([1.0, 1.0, 0.0]) + 0.3 * n))
        o = unit(out - (out @ u) * u)
        row = [b] + roll(b, u, o, h, ring)[:5]
        end, foot = b + h * u + 2 * ring * o, b + 0.62 * n + 0.25 * t
        down = float(np.linalg.norm(end - foot)) if h > 0.3 else 0.0
        for j in range(1, LV + 1):
            d = fall * j / LV
            if d < down:
                k = d / down
                row.append(end * (1 - k) + foot * k + 0.25 * np.sin(np.pi * k) * n)
            else:
                p, m = march(P, Nr, r, c, turn, d - down + 0.25, sign)
                row.append(p + lift_of(d - down, fall, 2.0 * ring) * m)
        collar.append(row)
        collar_at.append((r, c))
    collar = np.array(collar)
    # (the collar one curve round the neck, off the neck's skin; its front ends and its seam stay)
    whole = np.concatenate([collar, mirror(collar)[::-1]])
    # (it rests on the neck: what of its stand is over 6 mm off the neck's skin comes in, its leaf with it, less and less out to the leaf's edge)
    near = body.fields.off_skin(whole[:, 2], 0.6, 0.65, 1.0) - whole[:, 2]
    near *= np.minimum(1.0, 2.2 / np.maximum(np.linalg.norm(near, axis=1, keepdims=True), 1e-6)) * np.array([1.0, 1.0, 0.25])
    seat = np.minimum(np.arange(len(whole)), len(whole) - 1 - np.arange(len(whole)))
    near = ndimage.gaussian_filter1d(near * smooth((seat - 3.0) / 5.0)[:, None], 1.6, axis=0, mode="nearest")
    share = np.concatenate([[0.0, 0.6], np.ones(4), 1.0 - 0.75 * np.arange(1, whole.shape[1] - 5) / (whole.shape[1] - 6.0)])
    whole += share[None, :, None] * near[:, None]
    even = ndimage.gaussian_filter1d(whole, 2.0, axis=0, mode="nearest")
    # (where the roll line of the front turns round the neck it turns in a curve, not in a corner beside the neck)
    turned = np.exp(-((np.minimum(np.arange(len(whole)), len(whole) - 1 - np.arange(len(whole))) - R_GORGE - 2.0) / 4.0) ** 2)
    even += turned[:, None, None] * (ndimage.gaussian_filter1d(even, 3.2, axis=0, mode="nearest") - even)
    keep = np.minimum(np.arange(len(whole)), len(whole) - 1 - np.arange(len(whole)))
    whole[:, 1:] += (smooth((keep - 1) / 3.0)[:, None, None] * (even - whole))[:, 1:]
    # (its fold is highest behind and falls to the neck points and on into the lapels. Made level it stood up in two horns beside the neck as soon as it was worn: the idle pose
    # leans the nape 0.7 to 1.8 cm further down than the shoulders' ends of the collar)
    tall = whole[:, 4, 2].copy()
    behind_it = np.arange(len(whole))[len(collar) - 1 - N_NECK:len(collar) + 1 + N_NECK]
    level = 0.5 * (tall[len(collar) - 1] + tall[behind_it].max())
    round_ = np.minimum(np.arange(len(whole)), len(whole) - 1 - np.arange(len(whole))).astype(float)
    there = smooth((round_ - R_GORGE + 1.0) / 4.0)
    goal = level + 0.3 - 3.4 * s * (1.0 - smooth((round_ - R_GORGE - 3.0) / 12.0))
    up_by = there * np.clip(np.maximum(goal, whole[:, 0, 2] + 1.3) - tall, -3.6, 1.6)
    whole[..., 2] += ndimage.gaussian_filter1d(up_by, 1.2, mode="nearest")[:, None] * np.concatenate([[0.0, 0.5], np.ones(5), 1.0 - 0.9 * np.arange(1, whole.shape[1] - 6) / (whole.shape[1] - 7.0)])[None]
    whole[2:-2, 1:] = body.fields.off_skin(whole[2:-2, 1:].reshape(-1, 3), 0.7).reshape(whole[2:-2, 1:].shape)
    # (and the leaf lies on the coat: evened out along the neck it sank up to 6 mm into the shoulders, and the collar had no edge there)
    lies = seated(P, Nr, whole[1:-1, 6:], 0.42 + 0.12 * (np.arange(1, whole.shape[1] - 5) / float(LV)) ** 2)
    # (the fold's outer side goes with it)
    whole[1:-1, 3:6] += np.array([0.1, 0.35, 0.7])[None, :, None] * (lies[:, :1] - whole[1:-1, 6:7])
    whole[1:-1, 6:] = lies
    whole[len(collar) - 1, :, 0] = 0.0
    return np.array(lapel), lapel_at, whole[:len(collar)], collar_at


# ---------------------------------------------------------------------------------------------------------------------
# Finishing: the render mesh, the simulation mesh, the weights, the skin under it

def joint_of(name):
    """The bone of NAMES a body's bone goes with (the cloth does not follow a muscle, a twist or a hand; the collar does not follow the neck)"""
    side = name[-2:] if name[-2:] in ("_l", "_r") else ""
    if name in NAMES:
        return NAMES.index(name)
    for start, to in (("thigh", "thigh"), ("calf", "thigh"), ("foot", "thigh"), ("ball", "thigh"), ("clavicle", "clavicle"), ("upperarm", "upperarm"), ("lowerarm", "lowerarm"),
                      ("hand", "hand"), ("wrist", "hand"), ("index_", "hand"), ("middle_", "hand"), ("ring_", "hand"), ("pinky_", "hand"), ("thumb_", "hand")):
        if name.startswith(start) and side:
            return NAMES.index(to + side)
    if name.startswith("spine_04"):
        return NAMES.index("spine_04")
    if name.startswith(("neck", "head")):
        return NAMES.index("spine_05")
    return NAMES.index(name) if name in NAMES else 0


def column_at(coat, r, c0, cm):
    """The fractional column cm along row r from column c0 (the pattern's lengths; towards higher columns)"""
    far = np.concatenate([[0], np.cumsum(np.nan_to_num(coat.W[int(round(r))]))])
    return float(np.interp(far[int(c0)] + cm, far, np.arange(NC)))


def front_buttons(body, coat):
    """Where the three buttons and their holes are: (row, column of the left front)"""
    # (the reference body's, 11 cm apart and 3.4 cm in, for every body: the holes are drawn once, on the texture both fronts share. Placed by each body's own lengths the lowest button sat
    # up to 2 cm beside its hole, and the hole showed under it on the side that has none)
    return [(24.5, 4.72), (33.59, 4.87), (42.68, 4.97)]


def button_places(body, coat, grid):
    """The buttonholes on the texture (the hole starts at the button and runs to the edge's side)"""
    return np.array([bil(grid, r, c) for r, c in front_buttons(body, coat)])


def details(body, coat):
    """What is sewn on the trunk: the pockets' flaps, the half belt behind, the buttons. (name, points as a grid, which way they face, whose place in the texture)"""
    s, P = body.scale, coat.P
    Nr = grid_normals(P)
    z_row = np.nanmean(P[R_U:, :, 2], 1)
    row_at = lambda z: R_U + float(np.interp(-z, -z_row, np.arange(len(z_row))))
    tall = lambda r: max(float(coat.tall[int(round(r))]), 0.3)

    def slab(cells, high, soft=0.8):
        """Laid on the trunk at fractional (row, column) places, high cm over it, its border lower"""
        n, m = len(cells), len(cells[0])
        out, face = np.zeros((n, m, 3)), np.zeros((n, m, 3))
        for i in range(n):
            for j in range(m):
                nn = unit(bil(Nr, *cells[i][j]))
                edge = i in (0, n - 1) or j in (0, m - 1)
                out[i, j] = bil(P, *cells[i][j]) + (high * (soft if edge else 1.0)) * nn
                face[i, j] = nn
        return out, face

    def button(r, c, wide, high, ahead=False):
        """Turned from horn: a sunk middle, a rounded edge, down to the cloth. ahead: on its thread it leans up to 18 degrees back to where the wearer looks (on a wide body the front
        hangs turned 50 degrees away under it, and one saw its edge only)"""
        n0 = unit(bil(Nr, r, c))
        at, n, lean = bil(P, r, c) + high * n0, n0, 0.0
        if ahead:
            off = np.arccos(np.clip(n0[1], -1.0, 1.0))
            lean = min(np.radians(18.0), 0.6 * max(off - np.radians(32.0), 0.0))
            n = unit(np.cos(lean) * n0 + np.sin(lean) * unit(np.array([0.0, 1.0, 0.0]) - n0[1] * n0))
            at = at + 0.75 * wide * np.sin(lean) * n0
        e = unit(np.cross(n, [0.0, 0.0, 1.0]))
        f = np.cross(n, e)
        t = np.linspace(0, 2 * np.pi, 15)
        rings = [(0.02, 0.20), (0.62, 0.20), (0.80, 0.30), (0.94, 0.27), (1.0, 0.14), (0.93, 0.0)]
        pts = np.array([[at + wide * a * (np.cos(x) * e + np.sin(x) * f) + b * n for x in t] for a, b in rings])
        if lean > 0.0:
            # (its foot stays on the cloth)
            foot = pts[-1] - at
            foot = 0.62 * (foot - (foot @ n0)[:, None] * n0)
            pts[-1] += smooth(lean / np.radians(6.0)) * (bil(P, r, c) + 0.05 * n0 + foot - pts[-1])
        return pts, np.repeat(np.repeat(n[None, None], len(rings), 0), 15, 1)
    made = []
    other = lambda cells: [[(r, NC - 1 - c) for r, c in row] for row in cells]
    r_pocket = row_at(body.marks["hip"] + 9.0 * s)
    cells = []
    for i in range(6):
        v = 6.2 * s * i / 5.0
        cells.append([])
        for j in range(12):
            u = 15.0 * s * j / 11.0
            r = r_pocket + (v - 1.3 * s * (1 - j / 11.0) + (0.35 * s * (min(j, 11 - j) == 0) * -(i == 5))) / tall(r_pocket)
            cells[-1].append((r, column_at(coat, r, 0, 8.5 * s + u)))
    made.append(("flap_l", *slab(cells, 0.46), "flap_l"))
    made.append(("flap_r", *slab(other(cells), 0.46), "flap_l"))
    r_belt = row_at(body.marks["waist"] + 1.0 * s)
    cells = []
    for i in range(5):
        cells.append([])
        for j in range(21):
            u = 1.0 - abs(j / 10.0 - 1.0)
            v = (4.6 * (i / 4.0 - 0.5)) * (0.72 if min(j, 20 - j) == 0 else 1.0) * s
            r = r_belt + v / tall(r_belt)
            half = column_at(coat, r, CB, 11.5 * s * abs(j / 10.0 - 1.0))
            cells[-1].append((r, half if j >= 10 else 2 * CB + 1 - half if j < 10 else half))
    made.append(("belt", *slab(cells, 0.6), "belt"))
    for j in (1.7, 18.3):
        u = 11.5 * s * abs(j / 10.0 - 1.0)
        c = column_at(coat, r_belt, CB, u)
        made.append(("button", *button(r_belt, c if j > 10 else 2 * CB + 1 - c, 1.05 * s, 0.55), "button_0"))
    for r, c in front_buttons(body, coat):
        made.append(("button", *button(r, NC - 1 - c, 1.4 * s, 0.05, True), "button_0"))
    count = 0
    for i, m in enumerate(made):
        if m[0] == "button":
            made[i] = ("button_%d" % count,) + m[1:]
            count += 1
    return made


class Sheet:
    """A piece of the coat: a grid of the coat's points, its flat layout in cm; cells: which quads are cloth; leaf: points of a fold that lies on the trunk; face: which way
    a piece of its own looks; like: the piece whose place in the texture it has (the wearer's two sides share theirs); rim: free edges get thickness"""
    def __init__(self, name, ids, uv, cells=None, leaf=None, face=None, like=None, rim=True):
        self.name, self.ids, self.uv, self.cells, self.leaf, self.face, self.like, self.rim = name, ids, uv, cells, leaf, face, like, rim


def strip_uv(points):
    """A sheet's own flat layout (cm): along its rows by their lengths from the middle column, down by the mean distance between its rows"""
    rows, cols = points.shape[:2]
    wide = np.nan_to_num(np.linalg.norm(np.diff(points, axis=1), axis=2))
    u = np.concatenate([np.zeros((rows, 1)), np.cumsum(wide, 1)], 1)
    u -= u[:, cols // 2][:, None]
    with np.errstate(all="ignore"):
        tall = np.nan_to_num(np.nanmean(np.linalg.norm(np.diff(points, axis=0), axis=2), 1))
    v = np.concatenate([[0], np.cumsum(tall)])
    return np.stack([u, np.repeat(v[:, None], cols, 1)], 2)


def pack(boxes):
    """The pieces' places on the smallest square that takes them: (its side, a corner per piece)"""
    order = sorted(range(len(boxes)), key=lambda k: -boxes[k][1])
    for size in range(60, 400, 2):
        sky, at = np.zeros(size), [None] * len(boxes)
        for k in order:
            w = int(np.ceil(boxes[k][0]))
            if w > size:
                break
            tops = [sky[x:x + w].max() for x in range(size - w + 1)]
            x = int(np.argmin(tops))
            if tops[x] + boxes[k][1] > size:
                break
            at[k] = np.array([x, tops[x]], float)
            sky[x:x + w] = tops[x] + boxes[k][1]
        else:
            return float(size), at


def assemble(body, coat):
    """Every point of the coat once (flat), and its sheets as grids of those points"""
    P, ids = coat.P, coat.ids
    have = ids >= 0
    flat = [None] * (int(ids.max()) + 1)
    for i, p in zip(ids[have], P[have]):
        flat[i] = p

    def new(points):
        first = len(flat)
        flat.extend(points)
        return np.arange(first, first + len(points))
    sheets = []
    # the pattern as cut: along the rows by the pattern's lengths from a column of the panel, down by the rows' own distances
    far = np.concatenate([np.zeros((ROWS, 1)), np.cumsum(np.nan_to_num(coat.W), 1)], 1)
    down = np.concatenate([[0], np.cumsum(coat.tall[:-1])])
    vent = np.ones((ROWS - 1, NC - 1), bool)
    vent[R_VENT:, CB] = False
    flat_uv = lambda c0, c1, ref: np.stack([far[:, c0:c1 + 1] - far[:, ref][:, None], np.repeat(down[:, None], c1 - c0 + 1, 1)], 2)
    front, back = flat_uv(0, SEAM, N_F // 2), flat_uv(SEAM, CB, CB)
    sheets.append(Sheet("front_l", ids[:, :SEAM + 1], front, vent[:, :SEAM]))
    sheets.append(Sheet("back", ids[:, SEAM:NC - SEAM], np.concatenate([back, back[:, ::-1]], 1), vent[:, SEAM:NC - 1 - SEAM]))
    sheets.append(Sheet("front_r", ids[:, NC - 1 - SEAM:], front[:, ::-1], vent[:, NC - 1 - SEAM:], like="front_l"))
    grid_lap = np.zeros(coat.lap.shape[:2], int)
    grid_lap[:, 0] = ids[R_VENT:, CB + 1]
    grid_lap[:, 1:] = new(coat.lap[:, 1:].reshape(-1, 3)).reshape(len(grid_lap), N_LAP - 1)
    lap_uv = np.stack([np.repeat(-LAP * np.arange(N_LAP)[None], len(grid_lap), 0), np.repeat(down[R_VENT:, None], N_LAP, 1)], 2)
    seam = R_U + N_A // 2                                   # the sleeve's seam: under the arm
    order = np.concatenate([np.arange(seam, M), np.arange(0, seam + 1)])
    for side, name in ((0, "sleeve_l"), (1, "sleeve_r")):
        rings = coat.sleeves[side] if side == 0 else mirror(coat.sleeves[side])
        grid = np.zeros((len(rings), M), int)
        grid[0] = armhole_loop(ids, side)
        grid[1:] = new(rings[1:].reshape(-1, 3)).reshape(len(rings) - 1, M)
        sheets.append(Sheet(name, grid[:, order], strip_uv(rings[:, order]), like="sleeve_l"))
    sheets.append(Sheet("underlap", grid_lap, lap_uv, like="back"))
    lapel, lapel_at, collar, collar_at = revers(body, coat)
    for side, name in ((0, "lapel_l"), (1, "lapel_r")):
        pts = lapel if side == 0 else mirror(lapel)
        n = pts.shape[1] - 1
        grid = np.zeros(pts.shape[:2], int)
        for i, (r, c) in enumerate(lapel_at):
            grid[i, 0] = ids[r, c if side == 0 else NC - 1 - c]
        grid[:-1, 1:] = new(pts[:-1, 1:].reshape(-1, 3)).reshape(len(pts) - 1, n)
        grid[-1, 1:] = grid[-1, 0]
        leaf = np.zeros(grid.shape, bool)
        leaf[:-1, 1:] = True
        sheets.append(Sheet(name, grid, strip_uv(pts), leaf=leaf, like="lapel_l"))
    whole = np.concatenate([collar, mirror(collar)[::-1]])
    at = collar_at + [(r, NC - 1 - c) for r, c in collar_at[::-1]]
    grid = np.zeros(whole.shape[:2], int)
    for i, (r, c) in enumerate(at):
        grid[i, 0] = ids[r, c]
    grid[:, 1:] = new(whole[:, 1:].reshape(-1, 3)).reshape(len(whole), whole.shape[1] - 1)
    grid[len(collar)] = grid[len(collar) - 1]
    leaf = np.zeros(grid.shape, bool)
    leaf[:, 1:] = True
    half = strip_uv(collar)
    sheets.append(Sheet("collar", grid, np.concatenate([half, half[::-1]]), leaf=leaf))
    for name, pts, face, like in details(body, coat):
        grid = new(pts.reshape(-1, 3)).reshape(pts.shape[:2])
        round_ = name.startswith("button")
        if round_:
            grid[:, -1] = grid[:, 0]
            t = np.linspace(0, 2 * np.pi, pts.shape[1])
            wide = np.array([0.02, 0.62, 0.80, 0.94, 1.08, 1.25])[:, None] * 1.25
            uv = np.stack([wide * np.cos(t), wide * np.sin(t)], 2)
        else:
            uv = strip_uv(pts)
        sheets.append(Sheet(name, grid, uv, face=face, like=like, rim=not round_))
    return np.array(flat), sheets


def quads_of(sheet):
    g = sheet.ids
    a, b, e, d = g[:-1, :-1], g[:-1, 1:], g[1:, 1:], g[1:, :-1]
    ok = (a >= 0) & (b >= 0) & (e >= 0) & (d >= 0)
    if sheet.cells is not None:
        ok &= sheet.cells
    r, c = np.where(ok)
    return r, c


def seam_lines(sheets, vid, T):
    """The lines a tailor's needle leaves, on the texture: (kind, points). edge: a free edge with its row of stitches; hem; seam: two pieces joined; dart; notch"""
    out = []
    for sh, v in zip(sheets, vid):
        if sh.like not in (None, sh.name):
            continue
        last = v.shape[0] - 1

        def line(kind, rows, cols):
            at = [v[r, c] for r, c in zip(*np.broadcast_arrays(np.atleast_1d(rows), np.atleast_1d(cols)))]
            out.append((kind, np.array([T[i] for i in at if i >= 0])))
        if sh.name == "front_l":
            line("edge", range(R_BREAK, last + 1), 0)
            line("hem", last, range(v.shape[1]))
            line("seam", range(R_U, last + 1), SEAM)
            line("seam", range(R_U + 1), A_F)
            line("seam", R_U, range(A_F, SEAM + 1))
            line("seam", 0, range(A_F + 1))
            line("dart", range(R_U + 3, R_U + N_FIT - 5), 13)
        elif sh.name == "back":
            half = CB - SEAM
            line("hem", last, range(half + 1))
            line("seam", range(R_U, last + 1), 0)
            line("seam", range(R_U + 1), A_B - SEAM)
            line("seam", R_U, range(A_B - SEAM + 1))
            line("seam", 0, range(A_B - SEAM, half + 1))
            line("seam", range(R_VENT + 1), half)
            line("edge", range(R_VENT, last + 1), half)
            line("dart", range(R_U, R_U + N_FIT - 3), A_B - SEAM + 12)
        elif sh.name == "sleeve_l":
            line("seam", range(last + 1), 0)
            line("seam", range(last + 1), M)
            line("seam", 0, range(M + 1))
            line("seam", range(2, last + 1), M - 13)
            line("cuff", last, range(M + 1))
        elif sh.name == "lapel_l":
            line("edge", range(last + 1), v.shape[1] - 1)
            line("edge", 0, range(v.shape[1]))
        elif sh.name == "collar":
            line("edge", range(last // 2 + 1), v.shape[1] - 1)
            line("edge", 0, range(5, v.shape[1]))
        elif sh.name == "flap_l":
            line("edge", range(last + 1), 0)
            line("edge", last, range(v.shape[1]))
            line("edge", range(last + 1), v.shape[1] - 1)
            line("seam", 0, range(v.shape[1]))
        elif sh.name == "belt":
            line("edge", 0, range(v.shape[1]))
            line("edge", last, range(v.shape[1]))
            line("edge", range(last + 1), 0)
            line("edge", range(last + 1), v.shape[1] - 1)
        elif sh.name == "button_0":
            line("button", 0, 0)
    return out


def own_triangles(V, piece, S, ST, sim_piece, k=40):
    """Per vertex the nearest simulation triangle whose three particles are all of its own piece (0xFFFF: none)"""
    A, B, C = S[ST[:, 0]], S[ST[:, 1]], S[ST[:, 2]]
    of = sim_piece[ST[:, 0]] & sim_piece[ST[:, 1]] & sim_piece[ST[:, 2]]
    out = np.full(len(V), 0xFFFF)
    for bit in np.unique(piece):
        v, t = np.where(piece == bit)[0], np.where(of & bit)[0]
        if not len(t):
            continue
        near = t[cKDTree((A[t] + B[t] + C[t]) / 3).query(V[v], k=min(k, len(t)))[1].reshape(len(v), -1)]
        p = V[v][:, None]
        a, b, c = A[near], B[near], C[near]

        def to_edge(e, d):
            x = np.clip(((p - e) * d).sum(-1) / np.maximum((d * d).sum(-1), 1e-12), 0, 1)
            return ((p - e - d * x[..., None]) ** 2).sum(-1)
        ab, ac, ap = b - a, c - a, p - a
        d00, d01, d11, d20, d21 = (ab * ab).sum(-1), (ab * ac).sum(-1), (ac * ac).sum(-1), (ap * ab).sum(-1), (ap * ac).sum(-1)
        q = np.maximum(d00 * d11 - d01 * d01, 1e-12)
        y, z = (d11 * d20 - d01 * d21) / q, (d00 * d21 - d01 * d20) / q
        flat = ((ap - ab * y[..., None] - ac * z[..., None]) ** 2).sum(-1)
        far = np.where((y >= 0) & (z >= 0) & (y + z <= 1), flat, np.minimum(np.minimum(to_edge(a, ab), to_edge(a, ac)), to_edge(b, c - b)))
        out[v] = near[np.arange(len(v)), far.argmin(1)]
    return out


def finish(body, coat, layout=None):
    pos, tris, skin, marks, s = body.pos, body.tris, body.skin, body.marks, body.scale
    flat, sheets = assemble(body, coat)
    n_flat = len(flat)

    # ---- render vertices: per sheet its own; the triangles wound so that the sheets agree (the first by the body: outwards)
    vid, src, uv_cm, sheet_of = [], [], [], []
    for k, sh in enumerate(sheets):
        ok = sh.ids >= 0
        v = np.full(sh.ids.shape, -1)
        v[ok] = len(src) + np.arange(int(ok.sum()))
        vid.append(v)
        src += list(sh.ids[ok])
        uv_cm += list(sh.uv[ok])
        sheet_of += [k] * int(ok.sum())
    src, uv_cm, sheet_of = np.array(src), np.array(uv_cm), np.array(sheet_of)
    faces, directed = [], set()
    turned = {}
    for k, sh in enumerate(sheets):
        r, c = quads_of(sh)
        v = vid[k]
        q = np.stack([v[r, c], v[r, c + 1], v[r + 1, c + 1], v[r + 1, c]], 1)
        t = np.concatenate([q[:, [0, 1, 2]], q[:, [0, 2, 3]]])
        w = src[t]
        t = t[(w[:, 0] != w[:, 1]) & (w[:, 1] != w[:, 2]) & (w[:, 0] != w[:, 2])]
        w = src[t]
        if k == 0:
            n = np.cross(flat[w[:, 2]] - flat[w[:, 0]], flat[w[:, 1]] - flat[w[:, 0]])
            mid = flat[w].mean(1) - np.array([0.0, coat.centre, 0.0])
            mid[:, 2] = 0.0
            flip = float((n * mid).sum()) < 0
        elif sh.face is not None:
            n = np.cross(flat[w[:, 2]] - flat[w[:, 0]], flat[w[:, 1]] - flat[w[:, 0]])
            facing = {int(i): v for i, v in zip(sh.ids.ravel(), sh.face.reshape(-1, 3))}
            flip = sum(float(a @ facing[int(i)]) for a, i in zip(n, w[:, 0])) < 0
        else:
            same = sum((int(x), int(y)) in directed for i in range(3) for x, y in zip(w[:, i], w[:, (i + 1) % 3]))
            other = sum((int(y), int(x)) in directed for i in range(3) for x, y in zip(w[:, i], w[:, (i + 1) % 3]))
            flip = same > other
        if flip:
            t = t[:, [0, 2, 1]]
            w = src[t]
        turned[sh.name] = bool(flip)
        for i in range(3):
            directed.update(zip(w[:, i].tolist(), w[:, (i + 1) % 3].tolist()))
        faces.append(t)
    F = np.concatenate(faces)
    WF = src[F]
    normal = og.vertex_normals(flat, WF)
    # (where the lapel ends the edge is the front's alone again: its thickness goes the front's way, not the fold's)
    ends = [coat.ids[R_BREAK, 0], coat.ids[R_BREAK, NC - 1]]
    normal[ends] = og.vertex_normals(flat, np.concatenate([src[t] for t in faces[:3]]))[ends]

    # ---- the layout: the sheets beside each other on a square (the reference body's for every body: one set of textures)
    if layout is None:
        named = {sh.name: k for k, sh in enumerate(sheets)}
        own_place = [k for k, sh in enumerate(sheets) if sh.like in (None, sh.name)]
        lows = {k: uv_cm[sheet_of == k].min(0) for k in own_place}
        size, at = pack([np.ptp(uv_cm[sheet_of == k], axis=0) + 2.0 for k in own_place])
        place = np.zeros((len(sheets), 2))
        for k, xy in zip(own_place, at):
            place[k] = xy + 1.0 - lows[k]
        for k, sh in enumerate(sheets):
            if k not in own_place:
                place[k] = place[named[sh.like]]
        layout = dict(T=(uv_cm + place[sheet_of]) / size, size=size, boxes={sheets[k].name: (np.append(place[k] + lows[k], np.ptp(uv_cm[sheet_of == k], axis=0))).tolist() for k in own_place})
    T, size = layout["T"], layout["size"]

    # ---- the edges: every free edge gets thickness (over the edge, the inside at the edge, a facing's width in); a lapel's and the collar's towards the trunk
    edge = set(zip(WF[:, 0].tolist(), WF[:, 1].tolist())) | set(zip(WF[:, 1].tolist(), WF[:, 2].tolist())) | set(zip(WF[:, 2].tolist(), WF[:, 0].tolist()))
    whole = np.zeros(n_flat, bool)
    for sh in sheets:
        if not sh.rim:
            whole[sh.ids] = True
    border = [(x, y) for (x, y) in edge if (y, x) not in edge and not whole[x]]
    into = np.zeros_like(flat)
    centre = flat[WF].mean(1)
    for i in range(3):
        np.add.at(into, WF[:, i], centre - flat[WF[:, i]])
    after = {x: y for x, y in border}
    before = {y: x for x, y in border}
    first_of = {}
    for i, x in enumerate(src):
        first_of.setdefault(int(x), i)
    side = np.full(n_flat, -1.0)
    for sh in sheets:
        if sh.leaf is not None:
            side[sh.ids[sh.leaf]] = 1.0
    V, Nv, Tv, src_all = list(flat[src]), list(normal[src]), list(T), list(src)

    def add(p, n, t, x):
        V.append(p); Nv.append(n); Tv.append(t); src_all.append(x)
        return len(V) - 1
    # (the lapel's end is as thin as it is narrow: its thickness begins with it)
    thick = np.full(n_flat, THICK)
    for sh in sheets:
        if sh.name.startswith("flap"):
            thick[sh.ids] = 0.22
        if sh.name.startswith("lapel"):
            wide = np.linalg.norm(flat[sh.ids[:, -1]] - flat[sh.ids[:, 0]], axis=1)
            thick[sh.ids[sh.leaf]] = np.repeat((THICK * (0.3 + 0.7 * smooth(wide / 2.5)))[:, None], sh.ids.shape[1], 1)[sh.leaf]
    thick[ends] = 0.6 * THICK
    # (under a lapel's and the collar's edge the facing lies along the leaf, less than half of it wide: straight inwards it came out past the roll line and, where the lapel ends, through the front)
    under = {}
    for sh in sheets:
        if sh.leaf is None:
            continue
        G, first = sh.ids, int(np.argmax(sh.leaf.any(0)))
        across_leaf = np.array([walked(flat[G[i, first:]][::-1], FACING) for i in range(len(G))])
        for i in range(len(G)):
            if sh.leaf[i, -1]:
                under[int(G[i, -1])] = (float(i), G.shape[1] - 1 - across_leaf[i], sh)
        for row, turn in ((0, 1), (len(G) - 1, -1)):
            for j in np.where(sh.leaf[row])[0]:
                along = row + turn * walked(flat[G[::turn, j]], FACING)
                under[int(G[row, j])] = (along, (G.shape[1] - 1 - across_leaf[row]) if j == G.shape[1] - 1 else float(j), sh)
    rim = {}
    for x in after:
        t = flat[after[x]] - flat[before.get(x, x)]
        t /= max(np.linalg.norm(t), 1e-9)
        w = into[x] - t * np.dot(into[x], t)
        w -= normal[x] * np.dot(w, normal[x])
        w /= max(np.linalg.norm(w), 1e-9)
        n = side[x] * normal[x]
        t0 = np.array(T[first_of[x]])
        deep, m = flat[x] + w * FACING, n
        if x in under:
            i, j, sh = under[x]
            deep, m = bil(flat[sh.ids], i, j), side[x] * unit(bil(normal[sh.ids], i, j))
        rim[x] = [add(flat[x] - w * 0.10 + n * 0.5 * thick[x], -w, t0, x), add(flat[x] + n * thick[x], n, t0, x), add(deep + m * thick[x], m, t0 + [0.0, 0.004], x)]
    corner = {}
    for tri, wt in zip(F, WF):
        for i in range(3):
            corner[(int(wt[i]), int(wt[(i + 1) % 3]))] = (int(tri[i]), int(tri[(i + 1) % 3]))
    extra = []
    for x, y in border:
        ox, oy = corner[(x, y)]
        up, vp = [ox] + rim[x], [oy] + rim[y]
        for i in range(3):
            extra += [(vp[i], up[i], up[i + 1]), (vp[i], up[i + 1], vp[i + 1])]
    outer = len(src)
    V, Nv, Tv, src_all = np.array(V), np.array(Nv), np.array(Tv), np.array(src_all)
    # (a facing goes straight in from its edge, the cloth over it does not: where a fold runs beside the edge, the facing's inner end of the vent's underlap came out through the back
    # by up to 9 mm, a dark hook beside the vent)
    ground, up = trunk_points(coat)
    own_trunk = set(np.concatenate([sh.ids[sh.ids >= 0].ravel() for sh in sheets if sh.name in ("front_l", "front_r", "back", "underlap")]).tolist())
    ends_in = np.array([r[2] for x, r in rim.items() if x in own_trunk])
    tree = cKDTree(ground)
    for _ in range(2):
        far, near = tree.query(V[ends_in])
        out_by = ((V[ends_in] - ground[near]) * up[near]).sum(1)
        V[ends_in] += (np.where(far < 2.5, np.maximum(out_by + 0.25, 0.0), 0.0))[:, None] * -up[near]
    F = np.concatenate([F, np.array(extra)]) if extra else F

    # ---- the simulation mesh: the trunk from a little over the break down, every second to fourth column; one point for the vent's two sides above it
    P, ids = coat.P, coat.ids
    down = np.concatenate([[0], np.cumsum(coat.tall[:-1])])
    # (as even as the drawn rows allow, with one at the vent's top: two rows a centimetre apart there folded over each other in the Run, a sharp crease all round the skirt)
    even_rows = lambda a, b: [int(r) for r in np.round(np.linspace(a, b, max(1, round((b - a) / SIM_DOWN)) + 1))]
    sim_rows = even_rows(R_BREAK - 2, R_VENT) + even_rows(R_VENT, ROWS - 1)[1:]
    half = list(range(0, A_F - 1, SIM_FRONT)) + [A_F] + list(range(A_F + 4, A_B, 4)) + list(range(A_B, CB, SIM_BACK)) + [CB]
    cols = half + [NC - 1 - c for c in half[::-1]]
    S = (P - coat.fold)[np.ix_(sim_rows, cols)].copy()
    sid = np.arange(S.shape[0] * S.shape[1]).reshape(S.shape[:2])
    mid = len(half) - 1
    for i, r in enumerate(sim_rows):
        if r <= R_VENT:
            S[i, mid] = S[i, mid + 1] = 0.5 * (S[i, mid] + S[i, mid + 1])
            sid[i, mid + 1] = sid[i, mid]
    st = []
    for i in range(len(sim_rows) - 1):
        for j in range(len(cols) - 1):
            if j == mid and sim_rows[i + 1] > R_VENT:
                continue
            a, b, e, d = sid[i, j], sid[i, j + 1], sid[i + 1, j + 1], sid[i + 1, j]
            for t in ([(a, b, e), (a, e, d)] if (i + j) % 2 == 0 else [(a, b, d), (b, e, d)]):
                if len(set(t)) == 3:
                    st.append(t)
    used, renumber = np.unique(sid, return_inverse=True)
    sid = renumber.reshape(sid.shape)
    Sp = np.zeros((len(used), 3))
    Sp[sid.ravel()] = S.reshape(-1, 3)
    st = sid.ravel()[np.array(st)]
    # (the underlap: one more column beside the right half's edge; at the vent's top it is sewn to the left half)
    lap_sheet = [sh for sh in sheets if sh.name == "underlap"][0]
    top = sim_rows.index(R_VENT)
    laps = [int(lap_sheet.ids[r - R_VENT, -1]) for r in sim_rows[top + 1:]]
    col = [sid[top, mid - 1]] + [len(used) + i for i in range(len(laps))]
    more = []
    for i in range(len(laps)):
        a, b, e, d = col[i], sid[top + i, mid + 1], sid[top + i + 1, mid + 1], col[i + 1]
        more += [(a, b, e), (a, e, d)]
    st = np.concatenate([st, more])
    # (the triangles wound as the trunk's)
    if turned[sheets[0].name] is False:
        st = st[:, [0, 2, 1]]
    sim_down = down[sim_rows] - down[R_BREAK]
    swing, free_over = 30.0 * s, 30.0 * s
    limit_row = np.minimum(np.where(sim_down <= 0, 0.0, swing * smooth(sim_down / free_over * 0.5) * 2.0), swing)
    limit = np.zeros(len(used))
    limit[sid.ravel()] = np.repeat(limit_row[:, None], len(cols), 1).ravel()

    Sp, limit = np.concatenate([Sp, flat[laps]]), np.concatenate([limit, limit_row[top + 1:]])

    # (the sleeves are in it as points that do not swing: a vertex of a sleeve is bound to the triangle next to it, and that was the trunk's hem beside the hand)
    first = len(Sp)
    arms = []
    around, along = list(range(0, M, 7)), list(range(3, K_CAP + N_SL - 2, 5)) + [K_CAP + N_SL - 1]
    for sh in sheets:
        if sh.name.startswith("sleeve"):
            g = sh.ids[np.ix_(along, around)]
            n = first + len(arms) + np.arange(g.size).reshape(g.shape)
            arms += g.ravel().tolist()
            for i in range(len(along) - 1):
                for j in range(len(around)):
                    a, b, e, d = n[i, j], n[i, (j + 1) % len(around)], n[i + 1, (j + 1) % len(around)], n[i + 1, j]
                    st = np.concatenate([st, [(a, b, e), (a, e, d)]])
    Sp, limit = np.concatenate([Sp, flat[arms]]), np.concatenate([limit, np.zeros(len(arms))])

    # ---- skin weights of its own: the body's under each point (the arms' too), every helper joint's given to the joint it hangs from; what hangs below the hips goes
    # with the leg it hangs before or behind, and what hangs between them with both
    joint = np.array([joint_of(n) for n in skin.names])
    body_w = np.zeros((len(pos), len(NAMES)))
    np.add.at(body_w, (np.arange(len(pos))[:, None], joint[skin.bones]), skin.weights)
    _, near = cKDTree(pos).query(flat, k=3)
    own = body_w[near].mean(1)
    # (a cuff takes four fifths of the wrist's bend: with all of it, or half, the hand came nearer to it in the Run and the ROM)
    for side in "lr":
        hand, twist = NAMES.index("hand_" + side), NAMES.index("lowerarm_twist_01_" + side)
        own[:, twist] += 0.2 * own[:, hand]
        own[:, hand] *= 0.8
    trunk_ids = ids[ids >= 0]
    link = np.concatenate([WF[:, [0, 1]], WF[:, [1, 2]], WF[:, [2, 0]]])
    for _ in range(4):
        total = own.copy()
        count = np.ones(n_flat)
        np.add.at(total, link[:, 0], own[link[:, 1]])
        np.add.at(count, link[:, 0], 1.0)
        own = total / count[:, None]
    # (a ring of the sleeve moves as one from a hand under the armhole down: point by point it took the shape of each muscle's helper and crept round the arm)
    for sh in sheets:
        if sh.name.startswith("sleeve"):
            g = sh.ids[:, :-1]
            w = own[g]
            as_one = smooth((np.arange(len(g)) - K_CAP - 2) / 5.0)[:, None, None]
            ring = w.mean(1, keepdims=True)
            # (over the wrist the change is drawn out over a hand's breadth: in 2 cm, the cuff's last rings stepped out of the sleeve when the hand was bent)
            late = smooth((np.arange(len(g)) - len(g) + 2.0 * CUFF) / CUFF)[:, None, None]
            ring = ndimage.gaussian_filter1d(ring, 1.2, axis=0, mode="nearest") * (1.0 - late) + late * ndimage.gaussian_filter1d(ring, 3.5, axis=0, mode="nearest")
            w = w + as_one * (ring - w)
            own[g[1:]] = w[1:]
    # (the trunk below the arm: the arms' weights are none of its business, and it is smoothed the more the further it hangs)
    grid = np.zeros((ROWS, NC, len(NAMES)))
    have = ids >= 0
    grid[have] = own[ids[have]]
    low = grid[R_U:].copy()
    low[..., ARMS] = 0.0
    hang = np.clip((down[R_U:] - down[R_BREAK]) / max(down[-1] - down[R_BREAK], 1.0), 0, 1)[:, None, None]
    first = smooth(hang / 0.35)
    low = ndimage.gaussian_filter(low, (1.5, 2.5, 0), mode="nearest") * (1 - first) + ndimage.gaussian_filter(low, (3.0, 6.0, 0), mode="nearest") * first
    z, x = P[R_U:, :, 2], P[R_U:, :, 0]
    below = smooth((marks["hip"] + 3.0 - z) / max(marks["hip"] - marks["crotch"] + 9.0, 4.0))[..., None]
    leftward = smooth(0.5 + x / (2.0 * 6.5 * (marks["armpit"] / 116.4)))[..., None]
    legs = np.zeros_like(low)
    legs[..., 12:13], legs[..., 13:14] = leftward, 1.0 - leftward
    low = low * (1 - below) + legs * below
    fade = smooth(np.arange(ROWS - R_U) / 6.0)[:, None, None]
    grid[R_U:] = grid[R_U:] * (1 - fade) + low * fade
    own[ids[have]] = grid[have]
    # (a lapel and the collar move as the trunk under them)
    row_of = np.full(n_flat, ROWS)
    row_of[ids[have]] = np.where(have)[0]
    tree = cKDTree(flat[trunk_ids])
    for sh in sheets:
        # (what is sewn on: the shade it throws is not in its own place)
        if sh.leaf is not None or sh.face is not None or sh.name == "underlap":
            mine = np.unique(sh.ids)
            mine = mine[~np.isin(mine, trunk_ids)]
            on = trunk_ids[tree.query(flat[mine])[1]]
            own[mine], row_of[mine] = own[on], row_of[on]
    own /= np.maximum(own.sum(1, keepdims=True), 1e-6)
    sw = own[ids[np.ix_(sim_rows, cols)]].reshape(-1, len(NAMES))
    SW = np.zeros((len(used), len(NAMES)))
    SW[sid.ravel()] = sw
    SW = np.concatenate([SW, own[laps], own[arms]])

    # ---- which piece a point is of (a vertex is bound to no other piece's triangle, however near: the trunk beside a sleeve followed the arm): 1 / 2 the trunk's left and right
    # half, 4 / 8 the sleeves, 16 the underlap; what is sewn on goes with the half it lies on. A simulation point where pieces join has both
    left_of = lambda x: np.where(flat[x, 0] >= 0.0, 1, 2)
    piece = np.zeros(n_flat, int)
    piece[ids[:, :CB + 1][ids[:, :CB + 1] >= 0]] |= 1
    piece[ids[:, CB + 1:][ids[:, CB + 1:] >= 0]] |= 2
    bit = np.zeros(len(src), int)
    for k, (sh, v) in enumerate(zip(sheets, vid)):
        if sh.name == "back":
            bit[v[:, :CB - SEAM + 1][v[:, :CB - SEAM + 1] >= 0]], bit[v[:, CB - SEAM + 1:][v[:, CB - SEAM + 1:] >= 0]] = 1, 2
            continue
        own_bit = dict(front_l=1, front_r=2, sleeve_l=4, sleeve_r=8, underlap=16).get(sh.name)
        bit[sheet_of == k] = left_of(src[sheet_of == k]) if own_bit is None else own_bit
        fresh = np.unique(sh.ids[sh.ids >= 0])
        fresh = fresh[piece[fresh] == 0]
        piece[fresh] = left_of(fresh) if own_bit is None else own_bit
    lowest = piece & -piece
    vertex_piece = np.concatenate([bit, lowest[src_all[outer:]]])
    held_by = np.zeros(len(used), int)
    np.bitwise_or.at(held_by, sid.ravel(), piece[ids[np.ix_(sim_rows, cols)]].ravel())
    held_by[sid[top:, mid + 1]] |= 16
    held_by[sid[top, mid - 1]] |= 16
    sim_piece = np.concatenate([held_by, piece[laps], piece[arms]])

    # ---- the simulation triangle each vertex is drawn from: the nearest one of its own piece. The game takes it from here (UMwhOutfitSizeData::ClothTriangles). The engine's own nearest one was, for
    # the facings at the vent, the other side's: each stride drew them out into strips 10 to 28 cm long across the open vent
    own_triangle = own_triangles(V, vertex_piece, Sp, st, sim_piece)

    # ---- how deep a point lies in from the coat's open edges: its distance to the nearest less how far that edge opens when the cloth swings (cm; what the game may leave
    # undrawn of the garments under it)
    row_limit = np.minimum(np.where(down <= down[R_BREAK], 0.0, 2.0 * swing * smooth((down - down[R_BREAK]) / free_over * 0.5)), swing)
    front_edge = np.concatenate([P[:, 0], P[:, NC - 1], P[0, NP_B:NC - NP_B]])
    front_opens = np.concatenate([1.0 + row_limit, 1.0 + row_limit, np.ones(NC - 2 * NP_B)])
    tail = np.concatenate([P[-1], P[R_VENT:, CB], P[R_VENT:, CB + 1]])
    gape = np.minimum(row_limit[R_VENT:], 0.6 * (down[R_VENT:] - down[R_VENT]))
    tail_opens = np.concatenate([np.full(NC, 38.0 * s), gape, gape])
    cuffs = np.concatenate([flat[sh.ids[-1]] for sh in sheets if sh.name.startswith("sleeve")])

    def depth_from(points, edge_points, opens):
        ok = np.isfinite(edge_points[:, 0])
        return (np.linalg.norm(points[:, None] - edge_points[ok][None], axis=2) - opens[ok][None]).min(1)
    depth = depth_from(flat, front_edge, front_opens)
    in_sleeve = (piece & 12) > 0
    depth[~in_sleeve] = np.minimum(depth[~in_sleeve], depth_from(flat[~in_sleeve], tail, tail_opens))
    depth[in_sleeve] = np.minimum(depth[in_sleeve], depth_from(flat[in_sleeve], cuffs, np.full(len(cuffs), 2.0)))
    for sh in sheets:
        if sh.leaf is not None or sh.face is not None:
            mine = np.unique(sh.ids)
            mine = mine[~np.isin(mine, trunk_ids)]
            depth[mine] = depth[trunk_ids[tree.query(flat[mine])[1]]]
    depth[piece == 16] = 0.0
    cover = np.clip(np.round(10.0 * depth), 0, 255).astype(np.uint8)

    # ---- the skin under it: 0 culled (in a sleeve, under the yoke away from its edges), a value between: drawn in (under what hangs behind and beside), 1 whole
    value = np.ones(len(pos))
    n_body = og.vertex_normals(pos, tris)
    d, near = cKDTree(flat).query(pos)
    covered = np.einsum("ij,ij->i", flat[near] - pos, n_body) > 0.6 * d
    at_edge = np.zeros(n_flat, bool)
    at_edge[list(after)] = True
    to_edge, _ = cKDTree(flat[at_edge]).query(pos)
    sleeves = np.zeros(n_flat, bool)
    for sh in sheets:
        if sh.name.startswith("sleeve"):
            sleeves[sh.ids[1:]] = True
    fitted = covered & (d < 4.5) & (sleeves[near] | (row_of[near] < R_BREAK))
    value = np.where(fitted, np.minimum(value, 1.0 - smooth((to_edge - 1.5) / 2.0)), value)
    hem_z = float(np.nanmean(P[-1, :, 2]))
    hung = covered & (d < 6.0) & (skin.arm < 0.35) & (pos[:, 2] > hem_z) & (row_of[near] >= R_BREAK) & (row_of[near] < ROWS) & ~fitted
    value = np.where(hung, np.minimum(value, 1.0 - 0.72 * smooth((pos[:, 2] - hem_z - 3.0) / 10.0)), value)
    # (the arm, by the arm itself: its upper part's nearest cloth is the coat's side as often as the sleeve, and with the arm raised its back came through the sleeve. In a sleeve from
    # a hand's breadth above the wrist up it is never seen; where arm and trunk meet it is drawn in)
    wrist = np.quantile(pos[skin.share(lambda n: n.startswith("hand")) > 0.5, 2], 0.98)
    sleeve = pos[:, 2] > wrist + 12.0
    value = np.where(sleeve & (skin.arm > 0.35), 0.0, value)
    value = np.where(sleeve & (skin.arm > 0.12) & (skin.arm <= 0.35) & (to_edge > 3.0), np.minimum(value, 0.28), value)
    value = np.where(value < 0.05, 0.0, value)
    _, one = np.unique(np.round(pos * 100).astype(np.int64), axis=0, return_inverse=True)
    most = np.zeros(one.max() + 1)
    np.maximum.at(most, one.ravel(), value)
    value = most[one.ravel()]

    return dict(garment=GARMENT, V=V, N=Nv, T=Tv, F=F, share=np.ones(len(V)), names=NAMES, W=own[src_all], S=Sp, ST=st, limit=limit, sim_share=np.ones(len(Sp)), SW=SW,
                own_triangle=own_triangle, piece=vertex_piece.astype(np.uint8), cover=cover[src_all], sim_piece=sim_piece.astype(np.uint8), laps=np.array(laps),
                skin=value, uv_cm=size, layout=layout, outer=outer, sheet_of=sheet_of, lines=seam_lines(sheets, vid, T), holes=button_places(body, coat, T[vid[0]]), turned=json.dumps(turned), flat=flat, border=np.array(border))


# ---------------------------------------------------------------------------------------------------------------------
# The dummy's clothes for the pictures (a tunic and trousers of the body's own hull: the dummy is never shown undressed)

def tube(rings):
    n, m = rings.shape[:2]
    i = np.arange(n * m).reshape(n, m)
    a, b, e, d = i[:-1], np.roll(i, -1, 1)[:-1], np.roll(i, -1, 1)[1:], i[1:]
    return rings.reshape(-1, 3), np.concatenate([np.stack([a, b, e], 2).reshape(-1, 3), np.stack([a, e, d], 2).reshape(-1, 3)])


def dummy_clothes(body, centre):
    f, marks, s = body.fields, body.marks, body.scale
    a = 2.0 * np.pi * np.arange(72) / 72
    zs = np.arange(body.top - 0.8, marks["crotch"] - 8.0 * s, -1.5)
    rings = np.array([np.stack([r * np.cos(a), centre + r * np.sin(a), np.full(72, z)], 1) for z, r in ((z, f.ring(z, centre, 0.9, angles=a)) for z in zs)])
    tunic = tube(rings)
    legs_v, legs_f = [], []
    trunk_t = body.tris[(body.skin.arm[body.tris] < 0.5).all(1)]
    b = 2.0 * np.pi * np.arange(32) / 32
    for side in "lr":
        leg = trunk_t[(body.skin.leg[side][trunk_t] > 0.5).all(1)]
        rings = []
        for z in np.arange(marks["crotch"] - 1.0, 9.0 * s, -2.0):
            pts = og.slice_points(body.pos, leg, z)
            if len(pts) < 6:
                continue
            c = pts[ConvexHull(pts).vertices].mean(0)
            r = hull_radius(pts, c, b) + 0.9
            rings.append(np.stack([c[0] + r * np.cos(b), c[1] + r * np.sin(b), np.full(32, z)], 1))
        v, t = tube(np.array(rings))
        legs_f.append(t + sum(len(x) for x in legs_v))
        legs_v.append(v)
    return tunic[0], tunic[1], np.concatenate(legs_v), np.concatenate(legs_f)


def shot(parts, turn, size, scale, middle, across=0.0):
    """Shaded with the normals the file carries, both sides of a triangle as the game's two-sided fabric draws them; the hollows darkened by the depth around"""
    from own_garments_view import raster
    image = np.full((size[1], size[0], 3), 232.0)
    depth = np.full((size[1], size[0]), -1e3)
    c, s = np.cos(turn), np.sin(turn)
    turned = lambda p: np.stack([-(p[:, 0] * c - p[:, 1] * s), p[:, 2], p[:, 0] * s + p[:, 1] * c], 1)
    key, fill = unit(np.array([-0.55, 0.60, 0.58])), unit(np.array([0.75, 0.15, 0.55]))
    for p, n, t, colour in parts:
        if not len(t):
            continue
        q, m = turned(p)[t], turned(n)[t]
        front = np.cross(q[:, 2] - q[:, 0], q[:, 1] - q[:, 0])[:, 2] > 0
        m = np.where(front[:, None, None], m, -m).reshape(-1, 3)
        light = 0.20 + 0.72 * np.clip(m @ key, 0, 1) + 0.22 * np.clip(m @ fill, 0, 1)
        light *= np.where(front, 1.0, 0.78).repeat(3)
        px = np.stack([(q[..., 0].ravel() - across) * scale + size[0] / 2, size[1] / 2 - (q[..., 1].ravel() - middle) * scale, q[..., 2].ravel()], 1)
        raster(px, np.arange(len(px)).reshape(-1, 3), light[:, None] * np.array(colour, float)[None], image, depth)
    for wide in (0.6, 2.5):
        near = ndimage.gaussian_filter(np.maximum(depth, depth[depth > -999].min() - 5.0), wide * scale)
        image *= 1.0 - 0.45 * np.clip((near - depth) / (1.6 * wide), 0, 1)[..., None] * (depth > -999)[..., None]
    return image


def dressed(folder, kind):
    """The dummy (tunic, trousers) and the coat as parts of a picture"""
    d = np.load(os.path.join(folder, "%s_%s.npz" % (GARMENT, kind)), allow_pickle=True)
    parts = []
    for v, t, colour in ((d["body"], d["body_tris"], (150, 150, 155)), (d["head"], d["head_tris"], (150, 150, 155)), (d["tunic_V"], d["tunic_F"], (196, 190, 176)),
                         (d["legs_V"], d["legs_F"], (58, 60, 68))):
        v = v.astype(np.float64)
        parts.append((v, og.vertex_normals(v, t), t, colour))
    parts.append((d["V"].astype(np.float64), d["N"].astype(np.float64), d["F"], (150, 116, 84)))
    return d, parts


def picture(folder, out, kinds, size=(430, 800)):
    from PIL import Image
    rows = []
    for kind in kinds:
        d, parts = dressed(folder, kind)
        low, high = float(d["body"][:, 2].min()), float(d["head"][:, 2].max())
        scale = (size[1] - 30) / (high - low + 4.0)
        rows.append(np.concatenate([shot(parts, t, size, scale, 0.5 * (low + high)) for t in (0.0, 0.7, np.pi / 2, np.pi)], 1))
    Image.fromarray(np.concatenate(rows, 0).clip(0, 255).astype(np.uint8)).save(out, quality=90)


def closeups(folder, out, kind, views):
    """views: turn in degrees, height, cm across the picture's middle, cm high; separated by ; """
    from PIL import Image
    _, parts = dressed(folder, kind)
    made = [shot(parts, np.radians(t), (560, 560), 560.0 / tall, z, x) for t, z, x, tall in (map(float, v.split(",")) for v in views.split(";"))]
    Image.fromarray(np.concatenate(made, 1).clip(0, 255).astype(np.uint8)).save(out, quality=90)

# ---------------------------------------------------------------------------------------------------------------------

def make(job):
    """One body type's coat: written, and what it measures"""
    kind, layout, weights, out, npz, saved = job
    og.SAVED = saved
    body = Body(kind, weights)
    coat = trunk(body)
    hung = drape_sleeve(body, set_in(body, coat))
    coat.sleeves = [creases(body, hung, side) for side in (0, 1)]
    m = finish(body, coat, layout)
    og.write(os.path.join(out, "%s_%s.mwhg" % (GARMENT, kind)), m)
    if npz:
        tv, tf, lv, lf = dummy_clothes(body, coat.centre)
        np.savez(os.path.join(out, "%s_%s.npz" % (GARMENT, kind)), P=coat.P, body=body.pos, body_tris=body.tris, head=body.head[0], head_tris=body.head[1],
                 bone_names=np.array(NAMES), box_names=np.array(list(m["layout"]["boxes"])), boxes=np.array(list(m["layout"]["boxes"].values())), hole_points=m["holes"],
                 line_kinds=np.array([k for k, _ in m["lines"]]), line_ends=np.cumsum([len(t) for _, t in m["lines"]]), line_points=np.concatenate([t for _, t in m["lines"]]), tunic_V=tv, tunic_F=tf, legs_V=lv, legs_F=lf, sheet_names=np.array(list(json.loads(m["turned"]))),
                 **{k: v for k, v in m.items() if isinstance(v, np.ndarray) or k in ("uv_cm", "outer")})
    P, flat = coat.P, m["flat"]
    hem = float(np.nansum(np.linalg.norm(np.diff(P[-1], axis=0), axis=1)))
    gap = cKDTree(body.pos).query(flat)[0]
    stretch = np.linalg.norm(np.diff(P[R_BREAK:], axis=1), axis=2) / np.where(coat.W[R_BREAK:] > 0.01, coat.W[R_BREAK:], np.nan)
    report = dict(vertices=len(m["V"]), triangles=len(m["F"]), particles=len(m["S"]), free=int((m["limit"] >= 0.5).sum()), hem_cm=round(hem, 1),
                  z=[round(float(m["V"][:, 2].max()), 1), round(float(m["V"][:, 2].min()), 1)], least_gap_cm=round(float(gap.min()), 2),
                  gap_cm=[round(float(np.percentile(gap, q)), 2) for q in (1, 50, 99)], stretch=[round(float(np.nanpercentile(stretch, q)), 2) for q in (1, 50, 99)],
                  border_edges=len(m["border"]), turned=json.loads(m["turned"]), skin_culled=int((m["skin"] <= 0.1).sum()),
                  skin_drawn_in=int(((m["skin"] > 0.1) & (m["skin"] < 0.9)).sum()), uv_cm=round(float(m["uv_cm"]), 1), marks={k: round(v, 1) for k, v in body.marks.items()})
    return kind, report, m["layout"]


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--weights")
    p.add_argument("--out", required=True)
    p.add_argument("--types", default=",".join(og.TYPES))
    p.add_argument("--npz", action="store_true", help="the arrays too, for --view and the textures")
    p.add_argument("--jobs", type=int, default=6)
    p.add_argument("--saved", default=og.SAVED, help="the project's Saved folder (MwhP2/bt_<type>_*.bin)")
    p.add_argument("--view", help="no garments made: a picture of those --npz wrote")
    p.add_argument("--close", help="with --view: close-ups of the first type instead: turn (degrees),height,across,cm high;...")
    a = p.parse_args()
    kinds = a.types.split(",")
    if a.view:
        closeups(a.out, a.view, kinds[0], a.close) if a.close else picture(a.out, a.view, kinds)
        return
    os.makedirs(a.out, exist_ok=True)
    # (the reference body first: its layout is every body's)
    _, first, layout = make((og.REFERENCE, None, a.weights, a.out, a.npz, a.saved))
    report = {og.REFERENCE: first}
    others = [(kind, layout, a.weights, a.out, a.npz, a.saved) for kind in kinds if kind != og.REFERENCE]
    if others:
        with multiprocessing.Pool(max(min(a.jobs, len(others)), 1)) as pool:
            for kind, more, _ in pool.imap(make, others):
                report[kind] = more
                print(kind, flush=True)
    json.dump(report, open(os.path.join(a.out, "report_coat.json"), "w"), indent=1)
    for kind, r in report.items():
        print(kind, "verts", r["vertices"], "tris", r["triangles"], "particles", r["particles"], r["free"], "hem", r["hem_cm"], "z", r["z"], "gap", r["least_gap_cm"], r["gap_cm"],
              "stretch", r["stretch"], "border", r["border_edges"], "skin", r["skin_culled"], r["skin_drawn_in"])


if __name__ == "__main__":
    main()
