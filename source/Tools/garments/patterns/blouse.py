"""The Bell Blouse: a round yoke with a soft wide neckline, a loose body and wide bell sleeves, both gathered into the yoke. Our own design, made here from nothing but the
body's measures. One garment, one file (own_garments.py is the skirt's and the dress's; its body, its landmarks and its file format are used, nothing of it is changed).

  the pieces   a front and a back yoke (shoulder seams), a front, a back, two sleeves cut as raglans: their upper edges are 1.5 to 1.8 times as long as the yoke's edge
  the grids    the yoke: rings round the neck. The ring: rows from the yoke's seam down to the armpits, one closed round of columns (front, right sleeve, back, left sleeve).
               From there the body goes on as one tube (front, under the right arm, back, under the left arm) and each sleeve as its own (sleeve, under the arm)
  the drape    blouse_cloth.py: laid round the body and the arms as a shell, grown to the cut's size, let fall

  python blouse.py --weights <prefix of an mwh.outfitdump> --bodies <folder with MwhP2> --out <folder> [--types f_med_nrw,...] [--npz] [--jobs 4]

Writes BellBlouse_<type>.mwhg (own_garments.write: read by MwhWardrobeData -Mode=OwnGarments with -Garments=Tools/garments/own_garments.json)."""
import argparse
import json
import multiprocessing
import os
import sys

import numpy as np
from scipy import ndimage, sparse
from scipy.interpolate import RegularGridInterpolator
from scipy.spatial import ConvexHull, cKDTree

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [HERE, os.path.dirname(HERE)]
import blouse_cloth
import own_garments as og

NAME = "BellBlouse"
NF, NB, NS, NU = 60, 60, 84, 6      # columns of the front, the back, a sleeve, and under an arm (all of them multiples of the simulation's step)
NC = NF + NB + 2 * NS                # the ring's: the front from the left arm to the right one, the right sleeve, the back, the left sleeve
NY = NC // 2                         # the yoke's: every other one of the ring's
RY, RR, RB, RS = 10, 12, 30, 36      # rows of the yoke, the ring, the body below the armpits, the sleeves below the armpits
EASE = 0.75
BENDS = ((1, 0.060), (2, 0.006))   # the cloth's stiffness against folds, over so many cells
VOXEL = 0.5
# The sleeves (--sleeves). "tied", round 2 of cycle 8: a soft sleeve gathered into a band under the elbow, which the game skins to the arm, and a gathered bell sewn to that band,
# the one part of a sleeve that swings. "free", round 1: one wide sleeve hanging from the yoke to 0.72 of the forearm (in the game its cloth left the arm, and the arm came through it)
SLEEVES = "tied"
HEM_AT = {"tied": 1.0, "free": 0.72}   # how far down the forearm the sleeve's hem is
BAND_BELOW = 5.5                     # the band: cm down the forearm from the elbow (reference body)
BAND_ROW = 18                        # ... and its row of the sleeve's RS, on every body the same one: the textures, drawn once, have the band on it
BAND_EASE = (1.10, 2.5)              # its length round: the arm's girth there times this, plus this (cm)
BELL_GATHER, BELL_HEM = 1.6, 78.0    # the bell's upper edge against the band it is gathered into; its hem (cm round, reference body)
# The neckline (--neckline): cm out from the neck's foot in front, at the sides and behind, and how fast it runs from the sides' to the front's. "close", round 2: 1.4 cm nearer to
# the neck at the shoulders, a narrower V: the straps the skin's printed underwear has beside the neck showed inside the "wide" one of round 1
NECKLINE = "close"
TRUNK = "flank"                      # the trunk's skin under the blouse where the cloth keeps near its place (blouse_finish.py SKIN_KEPT): flank = not drawn down to where the arms press the panel on
#                                      the flank (round 2, the default), hidden = not drawn under the upper part only (round 2's first try), drawn = drawn in as under the rest (round 1)
NECK = {"close": (5.6, 0.9, 2.0, 2.2), "wide": (5.6, 2.3, 2.4, 1.6)}
MEND = True                          # (--mend 0: as before) every vertex drawn from five of the simulation's triangles (blouse_finish.py drawn_from; in the game mwh.Cloth.SmoothMapping 0
#                                      draws it from one again), the held rows of the simulation on the drawn cloth, and the gathers on the pattern's own evened weights from the yoke on
BELL_STEP = 2                        # a tied sleeve's bell: a simulation row every so many of its rows (--bell-step). 2: 8 free rows of 28 particles a bell; 3: 5 rows, 200 particles fewer
                                     # for the solver and fewer links from the band to the hem
# The cut and the bells (--round). 3, the default:
#   the body  no flare: the hem is cut to the hips (2: hips * 1.24 + 14 cm or bust * 1.34 + 10, 126 cm on the reference: the back lay on the body and all the surplus stood 8 to 12 cm before
#             the belly, a tent from the side). No row is cut narrower than the trunk there plus ease (a belly). The hem may leave its place by 7 cm, not 18: at 18 the panel's side swung
#             out past the forearm in the Run and came down over it (the arm's line is 4.6 to 12 cm outside the panel's skinned place; heavy body, Run, 1 frame in 6)
#   the bells draped as they hang from a HANGING arm: the game carries a bell on the forearm alone, so its place is the draped shape turned with the forearm. Draped with the arm out (2), it
#             stood 5 to 13 cm from where the cloth wanted to be as soon as the arm hung, the hem caved in and folded; and to let it hang at all, its points were given so much room
#             (1.05 cm a cm from the band) that the hem could reach the band: the forearm bare in the Run. Now 0.6 cm a cm: no point can get to the other side of the arm
#   the sleeves' pieces laid flat in straight rows: as a fan (2) the rows over and under the band bent into each other, and the texture's band was drawn over by them on half of the round
ROUND = 3
CUT = "straight"                       # round 4 (--cut): "straight" = the side seams straight down from the chest and the front 2.5 cm fuller at the yoke; "hips" = round 3's, tapered to the hips
HOOP_BEND = 0.25                     # round 4 (--hoop-bend): the stiffness against folds that run down the cloth (bends round a row), as a share of BENDS; below 1 the gathers' folds are kept further down
BODY_FOLDS = 2.0                     # round 4 (--body-folds): how high the body's folds are begun below the gathers, times round 3's 1.1 cm
BELL_FOLDS = 2.6                     # round 4 (--bell-folds): how high the bell's folds are begun at its hem (cm); at round 3's 1.2 the bell hung as a cone with a level ring for a hem
WIDE = "_ovw"                          # the wide body types: their arms swing past the hips so close (the arm's line 3.6 to 4.8 cm from the skin in the Run, the arm 3.4 thick) that the panel
#                                        between them needs less cloth and less room:
WIDE_CUT = "same"                      # ... their cut (--wide-cut): "same" as --cut, "hips" or "straight"
WIDE_SIDE_SWING = -1.0                 # ... and their side swing (--wide-side-swing, cm; below 0: --side-swing)
BODY_SWING = 0.0                     # how far the hem's middle may leave its place (cm, reference body; --body-swing; 0: SWING_BODY in blouse_finish.py, 7)
SIDE_SWING = 3.0                     # round 3: how far the panels' sides may leave their place where the arms swing past (cm, reference body; --side-swing; 0: the hem's room all round)
HANG = (0.96, -0.29)                 # the plumb line as the forearm of a hanging arm sees it, in the reference pose: along the forearm, and along the arm's upward side (measured in the
#                                      Idle on two bodies: 0.96 / -0.29 and 0.92..0.96 / -0.27..-0.34; the Walk 0.88..0.96 / -0.27..-0.46)
smooth = og.smooth
unit = lambda v: v / np.maximum(np.linalg.norm(v, axis=-1, keepdims=True), 1e-9)


class Body:
    """A body type: the measures the pattern needs, and the fields the cloth lies on"""

    def __init__(self, kind, skin, landmarks, reference=None):
        self.kind, self.skin = kind, skin
        self.pos, self.tris = og.load_body(kind)
        self.head = og.load_body(kind, "face")
        self.marks = landmarks.of(self.pos)
        self.every = np.concatenate([self.pos, self.head[0]])
        if reference is None:
            # (the places of the neck's foot, once, on the reference body: in front, at the sides, behind)
            aims = np.array([[0.0, 4.2, 131.7], [7.2, -1.6, 134.2], [-7.2, -1.6, 134.2], [0.0, -7.2, 133.0]])
            self.neck_points = cKDTree(self.every).query(aims)[1]
            self.scale = 1.0
        else:
            self.neck_points = reference.neck_points
            self.scale = (self.marks["armpit"] - self.marks["knee"]) / (reference.marks["armpit"] - reference.marks["knee"])
        self.neck = self.every[self.neck_points]                  # front, left, right, back
        self.arms = {s: self.arm(s) for s in "lr"}
        self.fields()

    def arm(self, s):
        """The arm's joints from its skin weights (the dumps have no bones)"""
        of = lambda starts: self.skin.share(lambda n: n.startswith(starts) and n.endswith("_" + s))
        up, low, hand = of(("upperarm",)), of(("lowerarm",)), of(("hand", "wrist", "index_", "middle_", "ring_", "pinky_", "thumb_"))
        whole = up + low + hand
        root = (up > 0.2) & (whole > 0.25) & (whole < 0.75)
        ring = self.pos[root]
        tops = ring[np.argsort(-ring[:, 2])[:12]].mean(0)
        pit = ring[np.argsort(ring[:, 2])[:12]].mean(0)
        a = dict(shoulder=ring.mean(0), elbow=self.pos[(up > 0.3) & (low > 0.3)].mean(0), wrist=self.pos[(low > 0.3) & (hand > 0.3)].mean(0), top=tops, pit=pit, share=whole, up=up, low=low + hand)
        a["line"] = np.array([a["shoulder"], a["elbow"], a["wrist"], a["wrist"] + unit(a["wrist"] - a["elbow"]) * 30.0])
        a["at"] = np.concatenate([[0], np.cumsum(np.linalg.norm(np.diff(a["line"], axis=0), axis=1))])
        return a

    def fields(self):
        pos, tris, skin, m = self.pos, self.tris, self.skin, self.marks
        reach = max(abs(a["wrist"][0]) for a in self.arms.values()) + 14.0
        self.cut_z = self.neck[0, 2] + 4.0                           # (nothing above the neck's foot: no chin)
        x, y = np.arange(-reach, reach + 0.01, VOXEL), np.arange(-34.0, 46.01, VOXEL)
        z = np.arange(m["crotch"] - 6.0, self.cut_z + 8.0, VOXEL)
        self.axes = (x, y, z)
        gx, gy = np.meshgrid(x, y, indexing="ij")
        flat = np.stack([gx.ravel(), gy.ravel()], 1)
        trunk = tris[(skin.arm[tris] < 0.5).all(1)]
        neck_tris = self.head[1][(self.head[0][self.head[1]][:, :, 2] < self.cut_z + 3.0).all(1)]
        hull = np.zeros((len(x), len(y), len(z)), bool)

        def inside(points):
            if len(points) < 6:
                return np.zeros(gx.shape, bool)
            eq = ConvexHull(points).equations
            return ((flat @ eq[:, :2].T + eq[:, 2]) <= 0).all(1).reshape(gx.shape)
        for k, h in enumerate(z):
            if h < self.cut_z:
                hull[:, :, k] = inside(np.concatenate([og.slice_points(pos, trunk, h), og.slice_points(self.head[0], neck_tris, h)]))
        # the arms, by the side of the skin a place is on (their skin and the shoulders')
        limb = np.zeros_like(hull)
        normals = og.vertex_normals(pos, tris)
        near = np.where(skin.arm > 0.15)[0]
        tree = cKDTree(pos[near])
        for a in self.arms.values():
            low, high = a["line"][:3].min(0) - 14.0, a["line"][:3].max(0) + 14.0
            i = [np.where((axis >= l) & (axis <= h))[0] for axis, l, h in zip(self.axes, low, high)]
            g = np.stack(np.meshgrid(*(axis[j] for axis, j in zip(self.axes, i)), indexing="ij"), -1).reshape(-1, 3)
            from_line = lambda q: np.min([np.linalg.norm(q - (p + np.clip(((q - p) @ (e - p)) / ((e - p) @ (e - p)), 0, 1)[:, None] * (e - p)), axis=1) for p, e in zip(a["line"][:-1], a["line"][1:])], 0)
            close = np.where(from_line(g) < 1.12 * np.percentile(from_line(pos[a["share"] > 0.6]), 98))[0]
            d, v = tree.query(g[close], k=5)
            w = 1.0 / (d + 0.05)
            side = np.einsum("ijk,ijk->ij", g[close][:, None] - pos[near[v]], normals[near[v]])
            hit = close[(side * w).sum(1) < 0]
            index = np.unravel_index(hit, [len(j) for j in i])
            limb[i[0][index[0]], i[1][index[1]], i[2][index[2]]] = True
        self.trunk = self.distance(hull, 1.4)
        self.limb = self.distance(limb, 0.8)
        both = hull | limb
        self.whole = self.distance(both, 0.9)
        # (from the waist down there is a skirt or trousers under it)
        room = 0.9 * smooth((m["waist"] + 3.0 - z) / 6.0)
        self.whole.grid_values = np.minimum(self.whole.grid_values, self.trunk.grid_values - room[None, None])
        # what a taut yoke lies on: the hollows before and behind the arms bridged
        r = 7.0 * self.scale / VOXEL
        out = ndimage.distance_transform_edt(~both) <= r
        self.cape = self.distance(ndimage.distance_transform_edt(out) > r, 1.6)
        keep = np.concatenate([np.ones(len(pos), bool), self.head[0][:, 2] < self.cut_z + 4.0])
        self.skin_pos, self.skin_normals = self.every[keep], np.concatenate([normals, og.vertex_normals(*self.head)])[keep]
        self.tree = cKDTree(self.skin_pos)

    def girth(self, s, t):
        """The arm's girth t cm down its line from the shoulder: the outline of its skin across the arm there"""
        a = self.arms[s]
        on = lambda x: np.array([np.interp(x, a["at"], a["line"][:, c]) for c in range(3)])
        d = unit(on(t + 1.0) - on(t - 1.0))
        p = self.pos[a["share"] > 0.5] - on(t)
        p = p[np.abs(p @ d) < 1.2]
        p = p - np.outer(p @ d, d)
        p = p[np.linalg.norm(p, axis=1) < 10.0 * self.scale]
        u = unit(np.cross(d, [0.0, 0.0, 1.0]))
        return float(ConvexHull(np.stack([p @ u, p @ np.cross(d, u)], 1)).area)      # (of a flat hull, area is the way round)

    def sleeve(self, s, start):
        """A tied sleeve's measures, cm round: at the armpit (start cm down the arm), over the elbow, the band, the bell's gathered edge and its hem; the band's place down the arm"""
        k, a = self.scale, self.arms[s]
        band_at = a["at"][1] + BAND_BELOW * k
        band = self.girth(s, band_at) * BAND_EASE[0] + BAND_EASE[1] * k
        biceps = max(self.girth(s, t) for t in np.linspace(start, a["at"][1] - 6.0 * k, 4)) * 1.15 + 5.0 * k
        elbow = max(self.girth(s, a["at"][1]) * 1.15 + 4.0 * k, band * 1.25)
        return dict(biceps=biceps, elbow=elbow, band=band, bell=band * BELL_GATHER, hem=BELL_HEM * k, band_at=band_at)

    def distance(self, solid, sigma):
        full = ndimage.gaussian_filter(solid.astype(np.float32), sigma) > 0.5
        d = (ndimage.distance_transform_edt(~full) - ndimage.distance_transform_edt(full)).astype(np.float32) * VOXEL
        d = ndimage.gaussian_filter(d, 0.8).astype(np.float64)
        f = RegularGridInterpolator(self.axes, d, bounds_error=False, fill_value=20.0)
        f.grid_values = d
        return f

    def hug(self, p, least, most=None):
        """The points no nearer to the skin itself than least and, if given, no farther than most"""
        p = p.copy()
        for _ in range(3):
            d, i = self.tree.query(p, k=4)
            w = 1.0 / (d + 0.05)
            w /= w.sum(1, keepdims=True)
            n = unit((self.skin_normals[i] * w[..., None]).sum(1))
            h = np.einsum("ij,ij->i", p - (self.skin_pos[i] * w[..., None]).sum(1), n)
            move = np.where((h < least) & (h > -4.0), least - h, 0.0)
            if most is not None:
                move = np.where(h > most, most - h, move)
            p += move[:, None] * n
        return p


def rays(field, origin, direction, level, far=60.0, step=0.25):
    """How far along each ray the field was last below level"""
    r = np.arange(0.0, far, step)
    p = origin[..., None, :] + direction[..., None, :] * r[:, None]
    v = field(p.reshape(-1, 3)).reshape(p.shape[:-1])
    below = v < level
    last = np.where(below.any(-1), below.shape[-1] - 1 - np.argmax(below[..., ::-1], -1), 0)
    last = np.minimum(last, len(r) - 2)
    a, b = np.take_along_axis(v, last[..., None], -1)[..., 0], np.take_along_axis(v, last[..., None] + 1, -1)[..., 0]
    return r[last] + step * np.clip((level - a) / np.maximum(b - a, 1e-6), 0, 1)


def round_the_neck(phi, front, side, back, power=1.6):
    """A measure that goes from one value in front (90 degrees) over the sides' to the one behind"""
    s = np.sin(phi)
    f, b = np.clip(s, 0, 1) ** power, np.clip(-s, 0, 1) ** power
    return side + (front - side) * f + (back - side) * b


class Yoke:
    """The surface the yoke lies on, by the angle round the neck and the way out from the neck's foot (cm along the surface)"""

    def __init__(self, body):
        b, k = body, body.scale
        self.body = b
        self.angles = np.linspace(0, 2 * np.pi, 181)[:-1]
        front, left, right, back = b.neck
        self.origin = np.array([0.0, 0.5 * (front[1] + back[1]) - 0.3, b.marks["armpit"] + 1.0 * k])
        theta = np.radians(np.arange(4.0, 112.0, 1.0))
        c, s = np.cos(self.angles), np.sin(self.angles)
        d = np.stack([np.outer(c, np.sin(theta)), np.outer(s, np.sin(theta)), np.broadcast_to(np.cos(theta), (len(c), len(theta)))], 2)
        near, taut = (rays(f, np.broadcast_to(self.origin, d.shape), d, EASE) for f in (b.whole, b.cape))
        # (taut over the hollows round the arms, on the skin at the neck)
        r = np.minimum(taut, near + 4.0 * smooth((theta - np.radians(38.0)) / np.radians(40.0)))
        r = ndimage.gaussian_filter(r, (2.0, 1.2), mode=("wrap", "nearest"))
        line = self.origin + d * r[..., None]
        foot = np.stack([round_the_neck(self.angles, front[i], 0.5 * (abs(left[0]) + abs(right[0])) * 0 + 0.5 * (left[i] + right[i]), back[i]) for i in range(3)], 1)
        foot[:, 0] = 0.5 * (left[0] - right[0]) * c
        # the way out along each line, 0 where it passes the neck's foot
        self.way = np.concatenate([np.zeros((len(c), 1)), np.cumsum(np.linalg.norm(np.diff(line, axis=1), axis=2), 1)], 1)
        at = np.argmin(np.linalg.norm(line - foot[:, None], axis=2), 1)
        zero = ndimage.gaussian_filter1d(self.way[np.arange(len(c)), at], 3.0, mode="wrap")
        self.way -= zero[:, None]
        self.line = line
        tops = [b.arms[s]["top"] for s in "lr"]
        reach = []
        for t in tops:
            i, j = np.unravel_index(np.argmin(np.linalg.norm(line - t, axis=2)), line.shape[:2])
            reach.append(self.way[i, j])
        self.shoulder = float(np.mean(reach))                        # from the neck's foot to the top of the arm

    def at(self, phi, way):
        """The surface's points at angles and ways out (arrays of one shape)"""
        phi, way = np.broadcast_arrays(np.asarray(phi, float), np.asarray(way, float))
        u = (phi % (2 * np.pi)) / (2 * np.pi) * len(self.angles)
        i = u.astype(int) % len(self.angles)
        f = u - np.floor(u)
        out = np.zeros(phi.shape + (3,))
        for n in np.ndindex(phi.shape):
            for k, w in ((i[n], 1 - f[n]), ((i[n] + 1) % len(self.angles), f[n])):
                for c in range(3):
                    out[n + (c,)] += w * np.interp(way[n], self.way[k], self.line[k, :, c])
        return out


def spaced(curve, count, closed=False):
    """count + 1 values 0..1 of a fine curve's parameter at even distances along it"""
    d = np.concatenate([[0], np.cumsum(np.linalg.norm(np.diff(curve, axis=0), axis=1))])
    return np.interp(np.linspace(0, d[-1], count + 1), d, np.linspace(0, 1, len(curve)))


class Pattern:
    """The grids: every point's place in the shell, the lengths each edge is cut to, which grid cells there are"""


def yoke_lines(yoke):
    """The neckline's and the seam's way out by angle"""
    k = yoke.body.scale
    front, side, back, power = NECK[NECKLINE]
    neckline = lambda phi: round_the_neck(phi, front * k, side * k, back * k, power)
    seam = lambda phi: round_the_neck(phi, 12.4 * k, yoke.shoulder + 2.8 * k, 11.6 * k)
    return neckline, seam


def shell(body):
    """The blouse laid round the body: ids and places"""
    k, m = body.scale, body.marks
    g = Pattern()
    yoke = Yoke(body)
    neckline, seam = yoke_lines(yoke)
    g.yoke = yoke
    # ---- the ring's columns on the seam
    corner = np.radians([33.0, 147.0, 216.0, 324.0])                # the raglan seams' heads: front left, front right, back right, back left
    parts = []
    for a, b, n in ((corner[0], corner[1], NF), (corner[1], corner[2], NS), (corner[2], corner[3], NB), (corner[3], corner[0] + 2 * np.pi, NS)):
        f = np.linspace(a, b, 200)
        parts.append(a + (b - a) * spaced(yoke.at(f, seam(f)), n)[:-1])
    g.ring_phi = np.concatenate(parts)
    # ---- the yoke, on the same columns: its last row is the ring's first
    phi = g.ring_phi
    t = np.linspace(0, 1, RY + 1)[:, None]
    Y = yoke.at(np.broadcast_to(phi, (RY + 1, NC)), neckline(phi) * (1 - t) + seam(phi) * t)
    # (the neckline lies on the skin; the further out, the more the yoke may bridge a hollow)
    for turn in range(12):
        Y = body.hug(Y.reshape(-1, 3), 0.45, np.repeat(0.45 + 5.0 * t ** 2, NC)).reshape(Y.shape)
        even = 0.25 * (np.roll(Y, 2, 1) + np.roll(Y, -2, 1))
        even[1:-1] += 0.25 * (Y[:-2] + Y[2:])
        even[[0, -1]] *= 2.0
        Y = 0.6 * Y + 0.4 * even
    g.Y = body.hug(Y.reshape(-1, 3), 0.45).reshape(Y.shape)
    head = g.Y[-1]
    # ---- the loop round each arm at the armpit, square to the arm
    g.loops = {}
    for s in "lr":
        a, side = body.arms[s], (1.0 if s == "l" else -1.0)
        d = unit(a["elbow"] - a["shoulder"])
        pit = a["pit"] - np.array([0, 0, 3.4 * k])
        start = float((pit - a["shoulder"]) @ d)
        g.loops[s] = dict(start=start, side=side)
    ids = {}
    ring = np.zeros((RR + 1, NC, 3))
    ring[0] = head
    # ---- the sleeves' tubes: round the arm's line, their planes turning at the elbow
    A = {}
    end_share = HEM_AT[SLEEVES]                                       # how far down the forearm the hem is
    fan = np.zeros(NS + NU + 1)
    alpha0 = 0.40                                                     # the underarm's half angle
    g.under_share = alpha0 / np.pi                                    # ... and its share of a round of the sleeve's shell
    g.measures, g.band_row, g.sleeve_at = {}, None, {}
    if SLEEVES == "tied":
        g.measures = {s: body.sleeve(s, g.loops[s]["start"]) for s in "lr"}
        g.band_row = BAND_ROW
    for s in "lr":
        a, loop = body.arms[s], g.loops[s]
        end = a["at"][1] + end_share * (a["at"][2] - a["at"][1])
        t = np.linspace(loop["start"], end, RS + 1)
        if SLEEVES == "tied":
            # (the band's row at its place under the elbow on every body, the rows over it and under it each evenly)
            t = np.concatenate([np.linspace(loop["start"], g.measures[s]["band_at"], BAND_ROW + 1), np.linspace(g.measures[s]["band_at"], end, RS - BAND_ROW + 1)[1:]])
        g.sleeve_at[s] = t
        soft = np.linspace(-6, 6, 13)
        w = np.exp(-(soft / 4.0) ** 2)
        line = lambda x: np.stack([np.interp(x, a["at"], a["line"][:, c]) for c in range(3)], -1)
        centre = (line(t[:, None] + soft) * w[:, None]).sum(1) / w.sum()
        centre[0] = line(t[0])
        d = unit(np.gradient(centre, axis=0))
        d[0] = unit(a["elbow"] - a["shoulder"])
        up = np.array([0, 0, 1.0]) - d[:, 2:3] * d
        up = unit(up)
        front = np.cross(up, d) * loop["side"]
        turn =np.concatenate([np.linspace(alpha0, 2 * np.pi - alpha0, NS + 1), np.linspace(2 * np.pi - alpha0, 2 * np.pi + alpha0, NU + 1)[1:-1]])
        # (the angle from the lower inner side to the front, over the outside, to the back)
        ray = -np.cos(turn)[None, :, None] * up[:, None] + np.sin(turn)[None, :, None] * front[:, None]
        r = rays(body.limb, np.broadcast_to(centre[:, None], ray.shape), ray, EASE + 0.35, 24.0)
        r = np.clip(r, 3.0 * k, 1.3 * np.median(r, 1, keepdims=True))        # (its inner side ends at the arm, not at the trunk)
        for i in range(1, len(r)):
            r[i] = np.maximum(r[i], r[i - 1] - 0.05)
        r = ndimage.gaussian_filter(r, (1.5, 3.0), mode=("nearest", "wrap"))
        r = np.maximum(r, r.mean(1, keepdims=True) * 0.8)
        if SLEEVES == "tied":
            # (the band: a round of its own length about the forearm, as far off the skin all the way round. The shell above runs into it; the bell's opens from it to four fifths of its hem)
            b, ms, i = g.band_row, g.measures[s], np.arange(RS + 1)
            around = lambda row, radius: float(np.linalg.norm(np.diff(np.concatenate([radius, radius[:1]])[:, None] * np.concatenate([ray[row], ray[row][:1]]), axis=0), axis=1).sum())
            skin = np.clip(rays(body.limb, np.broadcast_to(centre[:, None], ray.shape), ray, 0.0, 24.0), 1.5 * k, 9.0 * k)
            skin = ndimage.gaussian_filter(skin, (1.0, 3.0), mode=("nearest", "wrap"))
            gap = max((ms["band"] - around(b, skin[b])) / (2 * np.pi), 0.45)
            band = skin[b] + gap
            near = smooth((b - i) / 6.0)[:, None]
            r = np.where(i[:, None] < b, band[None] * (1 - near) + r * near, r)
            r[b - 1] = skin[b - 1] + gap
            r[b:] = band[None] + (0.8 * ms["hem"] / (2 * np.pi) - band.mean()) * ((i[b:] - b) / float(RS - b))[:, None]
            g.measures[s]["band_gap"] = gap
        A[s] = centre[:, None] + ray * r[..., None]                    # columns: sleeve from the front over the outside to the back, then under the arm to the front
    g.sleeve_t = end_share
    # ---- the body's rings under the armpits
    z0 = float(np.mean([A[s][0, [0, NS], 2].mean() for s in "lr"]))
    z_hem = m["hip"] + 7.0 * k
    zs = np.linspace(z0, z_hem, RB + 1)
    yc = yoke.origin[1] + 0.5
    ends = [np.arctan2(A[s][0, i, 1] - yc, A[s][0, i, 0]) % (2 * np.pi) for s, i in (("l", 0), ("r", 0), ("r", NS), ("l", NS))]
    fine = np.linspace(0, 2 * np.pi, 361)

    def ring_at(z, angle, level):
        o = np.stack([np.zeros(len(angle)), np.full(len(angle), yc), np.full(len(angle), z)], 1)
        d = np.stack([np.cos(angle), np.sin(angle), np.zeros(len(angle))], 1)
        return o, d, rays(body.trunk, o, d, level, 40.0)
    angles = []
    for a, b, n in ((ends[0], ends[1], NF), (ends[1], ends[2], NU), (ends[2], ends[3], NB), (ends[3], ends[0] + 2 * np.pi, NU)):
        f = np.linspace(a, b, 160)
        o, d, r = ring_at(z0, f, EASE + 0.5)
        angles.append(a + (b - a) * spaced(o + d * r[:, None], n)[:-1])
    angles = np.concatenate(angles)
    B, before = [], None
    for z in zs:
        o, d, r = ring_at(z, angles, EASE + 0.5)
        before = r if before is None else np.maximum(r, before - 0.04)
        B.append((o, d, before.copy()))
    R = ndimage.gaussian_filter(np.array([b[2] for b in B]), (1.5, 3.0), mode=("nearest", "wrap"))
    B = np.array([b[0] + b[1] * R[i][:, None] for i, b in enumerate(B)])
    # ---- the split row: the front's and the back's from the body, their ends and what is under the arm from the sleeves
    for c0, n, right_end, left_end in ((0, NF, ("r", 0), ("l", 0)), (NF + NU, NB, ("r", NS), ("l", NS))):
        first, last = (left_end, right_end) if c0 == 0 else (right_end, left_end)
        for q, end in ((0, first), (n, last)):
            miss = A[end[0]][0, end[1]] - B[0, (c0 + q) % B.shape[1]]
            reach = np.abs(np.arange(n + 1) - q) / 9.0
            fall = 1 - smooth(reach)
            cols = (c0 + np.arange(n + 1)) % B.shape[1]
            for i in range(6):
                B[i, cols] += miss * fall[:, None] * (1 - smooth(i / 6.0))
    B[0, NF:NF + NU + 1] = np.concatenate([A["r"][0, :1], A["r"][0, NS + 1:][::-1], A["r"][0, NS:NS + 1]])
    left = np.concatenate([A["l"][0, NS:NS + 1], A["l"][0, NS + 1:], A["l"][0, :1]])
    B[0, (np.arange(NU + 1) + NF + NU + NB) % B.shape[1]] = left
    for i in range(1, 6):
        for start in (NF, NF + NU + NB):
            cols = (start + np.arange(NU + 1)) % B.shape[1]
            f = 1 - smooth(i / 6.0)
            B[i, cols, 0] = B[i, cols, 0] * (1 - f) + (B[0, cols, 0]) * f
    # ---- the ring between the yoke's seam and the split row
    split = np.concatenate([B[0, :NF], A["r"][0, :NS], B[0, NF + NU:NF + NU + NB], A["l"][0, :NS + 1][::-1][:NS]])
    f = np.linspace(0, 1, RR + 1)[:, None, None]
    ring = head[None] * (1 - f) + split[None] * f
    # (out over the shoulder and the bust, evened, both ends kept)
    level = np.repeat(0.50 + 0.45 * smooth(np.arange(1, RR) / 5.0), NC)
    for turn in range(40):
        inner = 0.25 * (ring[:-2] + ring[2:] + np.roll(ring, 1, 1)[1:-1] + np.roll(ring, -1, 1)[1:-1])
        ring[1:-1] = push(body.whole, 0.5 * ring[1:-1] + 0.5 * inner, level)
    g.ring, g.body, g.sleeves = ring, B, A
    g.z0, g.z_hem = z0, z_hem
    return g


def push(field, p, level):
    """The points under level moved out along the field's slope"""
    shape = p.shape
    p = p.reshape(-1, 3).copy()
    level = np.broadcast_to(level, len(p))
    for _ in range(2):
        v = field(p)
        low = np.where(v < level)[0]
        if not len(low):
            break
        grad = np.stack([field(p[low] + e) - field(p[low] - e) for e in np.eye(3) * 0.4], 1)
        p[low] += unit(grad) * np.minimum(level[low] - v[low], 1.0)[:, None]
    return p.reshape(shape)


def lay_out(g):
    """One set of ids for the ring, the body's tube and the sleeves' tubes; and the grids the links run on: the body's (the ring's front and back above it) and each sleeve's"""
    count = 0
    ring = np.arange((RR + 1) * NC).reshape(RR + 1, NC)
    count = ring.size
    body = np.full((RR + 1 + RB, NF + NU + NB + NU), -1)
    front, back = np.arange(NF + 1), NF + NU + np.arange(NB + 1)
    rc_front, rc_back = np.arange(NF + 1), NF + NS + np.arange(NB + 1)
    body[:RR + 1, front] = ring[:, rc_front]
    body[:RR + 1, back] = ring[:, rc_back]
    P = [g.ring.reshape(-1, 3)]
    under = {}
    for s, start in (("r", NF), ("l", NF + NU + NB)):
        cols = start + np.arange(1, NU)
        under[s] = count + np.arange(NU - 1)
        body[RR, cols] = under[s]
        P.append(g.body[0, cols])
        count += NU - 1
    n = body.shape[1]
    body[RR + 1:] = count + np.arange(RB * n).reshape(RB, n)
    P.append(g.body[1:].reshape(-1, 3))
    count += RB * n
    sleeves = {}
    for s in "lr":
        ids = np.full((RR + 1 + RS, NS + NU), -1)
        # (columns from the front over the outside to the back, then under the arm)
        rc = NF + np.arange(NS + 1) if s == "r" else (NF + NS + NB + NS - np.arange(NS + 1)) % NC
        ids[:RR + 1, :NS + 1] = ring[:, rc]
        ids[RR, NS + 1:] = under[s][::-1] if s == "r" else under[s]
        ids[RR + 1:] = count + np.arange(RS * (NS + NU)).reshape(RS, NS + NU)
        P.append(g.sleeves[s][1:].reshape(-1, 3))
        count += RS * (NS + NU)
        sleeves[s] = ids
    g.ids = dict(ring=ring, body=body, **sleeves)
    g.P0 = np.concatenate(P)
    assert len(g.P0) == count
    return g


def cut(g, body):
    """The pattern: how wide each cell of a row is cut and how long each cell of a column, per grid"""
    k = body.scale
    length = lambda ids: np.linalg.norm(g.P0[np.roll(ids, -1, 1)] - g.P0[ids], axis=2)
    around = lambda z: og.perimeter(np.concatenate([og.slice_points(body.pos, body.tris[(body.skin.arm[body.tris] < 0.5).all(1)], z)]))
    m = body.marks
    bust = max(around(z) for z in np.linspace(m["armpit"] - 6 * k, m["armpit"] + 1 * k, 5))
    hips = max(around(z) for z in np.linspace(g.z_hem, g.z_hem + 12.0 * k, 5))
    chest, hem = bust * 1.20 + 10.0 * k, max(hips * 1.24 + 14.0 * k, bust * 1.34 + 10 * k)
    if ROUND >= 3:
        hem = max(hips * 1.08 + 8.0 * k, bust * 1.08 + 6.0 * k)
    if CUT == "straight":
        # (round 4: the side seams straight down from the chest, as a smock's: the gathers' folds have cloth to run on to the hem. Cut to the hips they died out a hand under the yoke)
        hem = max(hem, chest)
    under = 5.6 * k                                                  # the width under an arm
    rows_b = RR + 1 + RB
    grow = np.linspace(0, 1, RB + 1)
    wide = np.zeros((rows_b, NF + 2 * NU + NB))
    seam_len = length(g.ids["ring"])[0]
    front_seam, back_seam = seam_len[:NF].sum(), seam_len[NF + NS:NF + NS + NB].sum()
    whole = chest + (hem - chest) * grow ** 0.9
    if ROUND >= 3:
        # (it goes over what is under it at every height: a belly is wider than the hips)
        whole = np.maximum(whole, np.array([around(z) for z in np.linspace(g.z0, g.z_hem, RB + 1)]) * 1.06 + 6.0 * k)
        hem = float(whole[-1])
    front_share = 0.52
    if ROUND >= 3:
        # (the front's hem a little narrower than the back's: the side seams draw it back from the bust's plumb line towards the belly)
        front_share = 0.52 - 0.03 * grow
    F = (whole - 2 * under) * front_share
    Bk = (whole - 2 * under) * (1 - front_share)
    if CUT == "straight":
        # (... and the front fuller at the yoke: the bust takes up the gathers that the back keeps)
        F = F + 2.5 * k * (1 - grow)
    U = np.full(RB + 1, under) * (1 + 0.25 * grow)
    # (in the ring: from the gathered edge to the split row; the first three rows spread from the seam's own length)
    q = np.arange(RR + 1) / RR
    open_up = smooth(np.arange(RR + 1) / 3.0)
    top_f, top_b = max(1.72 * front_seam, 0.88 * F[0]), max(1.72 * back_seam, 0.88 * Bk[0])
    ring_f = front_seam + (top_f + (F[0] - top_f) * q - front_seam) * open_up
    ring_b = back_seam + (top_b + (Bk[0] - top_b) * q - back_seam) * open_up
    wide[:, :NF] = np.concatenate([ring_f, F[1:]])[:, None] / NF
    wide[:, NF + NU:NF + NU + NB] = np.concatenate([ring_b, Bk[1:]])[:, None] / NB
    ub = np.concatenate([np.full(RR, under), U]) / NU
    wide[:, NF:NF + NU] = wide[:, NF + NU + NB:] = ub[:, None]
    g.wide = {"body": wide}
    g.flat = {"front": np.concatenate([top_f + (F[0] - top_f) * q, F[1:]]), "back": np.concatenate([top_b + (Bk[0] - top_b) * q, Bk[1:]]), "under": ub * NU}
    g.tall = {}
    column = lambda ids: np.linalg.norm(g.P0[ids[1:]] - g.P0[ids[:-1]], axis=2)
    ring_tall = column(g.ids["ring"]).mean(0)
    ring_tall = ndimage.gaussian_filter1d(ring_tall, 3.0, mode="wrap")
    puff = np.ones(NC)
    for start in (NF, NF + NS + NB):                                   # (the sleeves' heads cut a little higher: they stand up from the seam)
        puff[start:start + NS] += 0.10 * np.sin(np.linspace(0, np.pi, NS))
    ring_tall = ring_tall * puff * 1.02
    tall = np.full((rows_b - 1, wide.shape[1]), (g.z0 - g.z_hem) * 1.03 / RB)
    # (longer over the bust: the front hem hangs level)
    tall[:RR, :NF + 1] = ring_tall[:NF + 1]
    tall[:RR, NF + NU:NF + NU + NB + 1] = ring_tall[NF + NS:NF + NS + NB + 1]
    g.tall["body"] = tall
    for s in "lr":
        a = body.arms[s]
        upper = 2 * np.pi * np.linalg.norm(g.sleeves[s][:8] - g.sleeves[s][:8].mean(1, keepdims=True), axis=2).mean()
        head = seam_len[NF:NF + NS].sum()
        biceps = max(upper * 1.18, 41.0 * k)
        t = np.linspace(0, 1, RS + 1)
        hem_wide = 90.0 * k
        sleeve = biceps + (hem_wide - biceps) * (0.35 * t + 0.65 * t ** 2)
        strip = under * (1 + 0.8 * t)
        if SLEEVES == "tied":
            # (down to the band: a little fuller over the elbow, gathered into the band over three rows. The band, two rows. The bell: gathered into it from below, flaring to its hem.
            # Under the arm: at the band and in the bell the share of a round that the shell's columns have there)
            b, ms, i = g.band_row, g.measures[s], np.arange(RS + 1)
            biceps, hem_wide = ms["biceps"], ms["hem"]
            above = ms["biceps"] + (ms["elbow"] - ms["biceps"]) * np.clip(i / (b - 1.0), 0, 1)
            below = ms["bell"] + (ms["hem"] - ms["bell"]) * np.clip((i - b) / float(RS - b), 0, 1) ** 1.15
            sleeve = np.where(i < b, ms["band"] + (above - ms["band"]) * smooth((b - 1 - i) / 3.0), ms["band"] + (below - ms["band"]) * smooth((i - b) / 3.0))
            strip = np.where(i < b, under + (g.under_share * ms["band"] - under) * smooth(i / float(b)), g.under_share * sleeve)
        over = sleeve - strip
        top = 1.80 * head
        ring_s = head + (top + (over[0] - top) * q - head) * open_up
        w = np.zeros((RR + 1 + RS, NS + NU))
        w[:, :NS] = np.concatenate([ring_s, over[1:]])[:, None] / NS
        w[:, NS:] = np.concatenate([np.full(RR, under), strip])[:, None] / NU
        g.wide[s] = w
        g.flat[s] = np.concatenate([top + (over[0] - top) * q, over[1:]])
        g.flat["under_" + s] = w[:, NS] * NU
        tl = np.zeros((RR + RS, NS + NU))
        rc = NF + np.arange(NS + 1) if s == "r" else (NF + NS + NB + NS - np.arange(NS + 1)) % NC
        tl[:RR, :NS + 1] = ring_tall[rc]
        end = a["at"][1] + g.sleeve_t * (a["at"][2] - a["at"][1])
        # (the outside runs over the elbow: longer than the arm's line; the hem dips under the arm)
        tl[RR:] = np.diff(g.sleeve_at[s])[:, None] * 1.04
        g.tall[s] = tl
    g.sizes = dict(bust=bust, hips=hips, chest=chest, hem=hem, front=[front_seam, top_f, F[0]], back=[back_seam, top_b, Bk[0]], sleeve=[head, top, biceps, hem_wide])
    return g


def link_up(g):
    """The edges and bends of the three grids"""
    A, B, S, C, K = [], [], [], [], []
    T = [[], [], [], []]
    P = g.P0

    def add(a, b, rest, k):
        m = (a >= 0) & (b >= 0)
        a, b, rest = a[m], b[m], np.broadcast_to(rest, a.shape if a.shape == m.shape else m.shape)[m] if np.ndim(rest) else np.full(int(m.sum()), rest)
        A.append(a); B.append(b); S.append(np.linalg.norm(P[a] - P[b], axis=1)); C.append(rest); K.append(np.full(len(a), k))

    def bend(a, b, c, k):
        m = (a >= 0) & (b >= 0) & (c >= 0)
        for x, y in zip(T, (a[m], b[m], c[m], np.full(int(m.sum()), k))):
            x.append(y)
    for name in ("body", "l", "r"):
        ids, w, t = g.ids[name], g.wide[name], g.tall[name]
        right = np.roll(ids, -1, 1)
        rows = slice(0, None) if name == "body" else slice(0, None)
        add(ids[rows], right[rows], w[rows], 1.0)
        # (the raglan columns are in two grids: their links twice, no harm)
        add(ids[:-1], ids[1:], t, 1.0)
        mid = 0.5 * (w[:-1] + w[1:])
        skew = np.sqrt(mid ** 2 + (0.5 * (t + np.roll(t, -1, 1))) ** 2)
        cell = (ids[:-1] >= 0) & (right[:-1] >= 0) & (ids[1:] >= 0) & (right[1:] >= 0)
        add(np.where(cell, ids[:-1], -1), right[1:], skew, 0.32)
        add(np.where(cell, right[:-1], -1), ids[1:], skew, 0.32)
        for step, k in BENDS:
            a, c = np.roll(ids, step, 1), np.roll(ids, -step, 1)
            gap = np.zeros(ids.shape, bool)
            for j in range(-step, step + 1):
                gap |= np.roll(ids, j, 1) < 0
            bend(np.where(gap, -1, a), ids, c, k * HOOP_BEND)
            bend(ids[:-2 * step], ids[step:-step], ids[2 * step:], k)
    return [np.concatenate(x) for x in (A, B, S, C, K)], [np.concatenate(x) for x in T]


def pleats(seed=41):
    """The gathers along the ring's columns: 0 in a hollow, 1 on a ridge; fine ones as they are at the seam, and every two of them run into one further down"""
    rng = np.random.default_rng(seed)
    fine, wide = np.zeros(NC), np.zeros(NC)
    for start, n, folds in ((0, NF, 9), (NF, NS, 12), (NF + NS, NB, 9), (NF + NS + NB, NS, 12)):
        # (every fold a little wider or narrower than the next; none on the raglan seams)
        steps = np.concatenate([[0], np.cumsum(rng.uniform(0.75, 1.3, folds))])
        at = np.interp(np.arange(n), np.linspace(0, n, folds + 1), steps / steps[-1] * folds)
        edge = smooth(np.minimum(np.arange(n), n - np.arange(n)) / 4.0)
        high = np.interp(at, np.arange(folds + 1), rng.uniform(0.7, 1.15, folds + 1))
        fine[start:start + n] = (0.5 - 0.5 * np.cos(2 * np.pi * at)) * edge * high
        wide[start:start + n] = (0.5 - 0.5 * np.cos(np.pi * at)) * edge * high[::-1]
    return fine, wide


def drape(g, body, quick=1.0):
    links, bends = link_up(g)
    held = np.zeros(len(g.P0), bool)
    held[g.ids["ring"][:3]] = True                                     # the stitched edge and what the gathers' stitches hold in shape under it
    if SLEEVES == "tied":
        for s in "lr":
            held[g.ids[s][RR + g.band_row - 1:RR + g.band_row + 3]] = True   # the band's two rows, and the bell's gathers under it
    # the gathers begun
    fine, wide = pleats()
    P = g.P0.copy()
    done = np.zeros(len(P), bool)
    for name, columns in (("body", np.concatenate([np.arange(NF + 1), np.full(NU - 1, -1), NF + NS + np.arange(NB + 1), np.full(NU - 1, -1)])),
                          ("r", np.concatenate([NF + np.arange(NS + 1), np.full(NU - 1, -1)])), ("l", np.concatenate([(NF + NS + NB + NS - np.arange(NS + 1)) % NC, np.full(NU - 1, -1)]))):
        ids = g.ids[name]
        rows = np.arange(len(ids))
        f, w = (np.where(columns < 0, 0.0, x[columns]) for x in (fine, wide))
        blend = smooth((rows - 4.0) / 16.0)[:, None]
        high = np.interp(rows, [0, 1, 2, 5, RR, RR + 16], [0.0, 0.24, 0.42, 0.60, 0.70, 1.1 * (BODY_FOLDS if name == "body" else 1.0)])[:, None]
        if name != "body" and SLEEVES == "tied":
            # (the sleeve's gathers end flat in the band and begin anew under it: fine at the band, every two of them one fold at the hem)
            b = RR + g.band_row
            blend = np.where(rows < b, smooth((rows - 4.0) / 16.0), smooth((rows - b - 3.0) / 9.0))[:, None]
            high = np.interp(rows, [0, 1, 2, 5, RR, b - 6, b - 1, b, b + 1, b + 2, b + 6, len(rows) - 1], [0.0, 0.24, 0.42, 0.60, 0.70, 0.55, 0.0, 0.0, 0.24, 0.42, 0.80 * BELL_FOLDS / 1.2, BELL_FOLDS])[:, None]
        lift = (f[None] * (1 - blend) + w[None] * blend) * high
        have = ids >= 0
        X = np.where(have[..., None], g.P0[ids], 0.0)
        normal = np.zeros(X.shape)
        flat = og.vertex_normals(g.P0, og.quad_tris(grid_faces(ids[:, ::-1] if name == "l" else ids)[0]))
        normal[have] = flat[ids[have]]
        new = have & ~done[ids]
        P[ids[new]] = (X + normal * lift[..., None])[new]
        done[ids[new]] = True
    f = body.whole
    field = (f.grid_values, [a[0] for a in body.axes], VOXEL)
    phases = [dict(steps=int(300 * quick), grow=int(260 * quick), iters=14, gravity=0.012, damping=0.93, contact=0.6),
              dict(steps=int(900 * quick), iters=14, gravity=0.030, damping=0.98),
              dict(steps=int(500 * quick), iters=16, gravity=0.012, damping=0.93)]
    pull = np.tile([0.0, 0.0, -1.0], (len(P), 1))
    if SLEEVES == "tied" and ROUND >= 3:
        # (a bell falls as it does from a hanging arm: the forearm carries it in the game)
        for s in "lr":
            a = body.arms[s]
            d = unit(a["wrist"] - a["elbow"])
            up = unit(np.array([0.0, 0.0, 1.0]) - d[2] * d)
            pull[g.ids[s][RR + g.band_row + 1:].ravel()] = unit(HANG[0] * d + HANG[1] * up)
    g.P = blouse_cloth.simulate(P, held, links, bends, field, phases, thickness=0.65, pull=pull)
    g.links, g.held = links, held
    return g

def ring_out(R):
    """A grid of rows round something: its outward side"""
    across = np.roll(R, -1, 1) - np.roll(R, 1, 1)
    down = np.gradient(R, axis=0)
    return np.cross(across, down) * -1.0


def grid_faces(ids):
    """The cells of a closed grid whose corners are all there"""
    r, c = np.meshgrid(np.arange(len(ids) - 1), np.arange(ids.shape[1]), indexing="ij")
    right = np.roll(ids, -1, 1)
    a, b, d, e = ids[:-1], right[:-1], ids[1:], right[1:]
    ok = (a >= 0) & (b >= 0) & (d >= 0) & (e >= 0)
    return np.stack([a[ok], b[ok], e[ok], d[ok]], 1), r[ok], c[ok]


def through_itself(P, faces):
    """The cloth's edges that pass through another of its triangles (its folds, the sleeves and the body), by a ray along each edge"""
    a, b, c = P[faces[:, 0]], P[faces[:, 1]], P[faces[:, 2]]
    edges = np.unique(np.sort(np.concatenate([faces[:, [0, 1]], faces[:, [1, 2]], faces[:, [2, 0]]]), 1), axis=0)
    mid = 0.5 * (P[edges[:, 0]] + P[edges[:, 1]])
    centre = (a + b + c) / 3
    pairs = cKDTree(mid).query_ball_tree(cKDTree(centre), 1.4)
    e = np.repeat(np.arange(len(edges)), [len(x) for x in pairs])
    t = np.concatenate([np.array(x, int) for x in pairs])
    apart = ~(faces[t][:, :, None] == edges[e][:, None, :]).any((1, 2))
    e, t = e[apart], t[apart]
    o, d = P[edges[e, 0]], P[edges[e, 1]] - P[edges[e, 0]]
    u, v = b[t] - a[t], c[t] - a[t]
    h = np.cross(d, v)
    det = np.einsum("ij,ij->i", u, h)
    det = np.where(np.abs(det) < 1e-12, 1e-12, det)
    s = o - a[t]
    x = np.einsum("ij,ij->i", s, h) / det
    q = np.cross(s, u)
    y = np.einsum("ij,ij->i", d, q) / det
    z = np.einsum("ij,ij->i", v, q) / det
    hit = (x >= 0) & (y >= 0) & (x + y <= 1) & (z >= 0) & (z <= 1)
    return edges[np.unique(e[hit])]


def untangle(g, body, turns=12):
    """Where the cloth still goes through itself (deep in the fold between a heavy arm and the trunk): evened out there until it no longer does"""
    ids = [g.ids[n] for n in ("body", "l", "r")]
    faces = np.concatenate([og.quad_tris(grid_faces(i[:, ::-1] if k == 1 else i)[0]) for k, i in enumerate(ids)])
    ia, ib, _, _, stiff = g.links
    m = stiff > 0.9
    n = len(g.P)
    near = sparse.coo_matrix((np.ones(2 * int(m.sum())), (np.concatenate([ia[m], ib[m]]), np.concatenate([ib[m], ia[m]]))), shape=(n, n)).tocsr()
    near = sparse.diags(1.0 / np.maximum(np.asarray(near.sum(1)).ravel(), 1.0)) @ near
    left = []
    for turn in range(turns):
        edges = through_itself(g.P, faces)
        left.append(len(edges))
        if not len(edges):
            break
        reach = cKDTree(g.P[np.unique(edges)]).query(g.P)[0]
        share = np.where(g.held, 0.0, smooth((2.2 + 0.15 * turn - reach) / 1.6))[:, None]
        for _ in range(4):
            g.P = g.P * (1 - 0.6 * share) + (near @ g.P) * 0.6 * share
            moved = share[:, 0] > 0
            g.P[moved] = push(body.whole, g.P[moved], 0.5)
    g.tangles = left
    return g


def make_shell(kind, weights):
    """The blouse of a body type laid round it and cut, not draped yet"""
    skin = og.Skin(weights)
    landmarks = og.Landmarks(skin)
    base = Body(og.REFERENCE, skin, landmarks)
    body = base if kind == og.REFERENCE else Body(kind, skin, landmarks, base)
    return cut(lay_out(shell(body)), body), body


def make(job):
    """One body type's blouse: written, and what it measures (a wide body's by the wide bodies' settings)"""
    global CUT, SIDE_SWING
    kind, layout, weights, out, npz, quick, again = job
    all_cut, all_swing = CUT, SIDE_SWING
    if kind.endswith(WIDE):
        CUT, SIDE_SWING = CUT if WIDE_CUT == "same" else WIDE_CUT, SIDE_SWING if WIDE_SIDE_SWING < 0 else WIDE_SIDE_SWING
    try:
        return make_one(kind, layout, weights, out, npz, quick, again)
    finally:
        CUT, SIDE_SWING = all_cut, all_swing


def make_one(kind, layout, weights, out, npz, quick, again):
    import blouse_finish
    g, body = make_shell(kind, weights)
    before = os.path.join(out, "%s_%s.npz" % (NAME, kind))
    if again and os.path.exists(before):
        g.P, g.links, g.tangles = np.load(before)["welded_p"][:len(g.P0)], link_up(g)[0], []
    else:
        untangle(drape(g, body, quick), body)
    m = blouse_finish.finish(g, body, layout)
    og.write(os.path.join(out, "%s_%s.mwhg" % (NAME, kind)), m)
    if npz:
        np.savez(os.path.join(out, "%s_%s.npz" % (NAME, kind)), body=body.pos, body_tris=body.tris, head=body.head[0], head_tris=body.head[1], **{k: v for k, v in m.items() if isinstance(v, np.ndarray) or k in ("uv_cm", "outer")})
    ia, ib, _, length, stiff = g.links
    edge = stiff > 0.9
    stretch = np.linalg.norm(g.P[ia] - g.P[ib], axis=1)[edge] / length[edge]
    n0 = len(g.P0)
    cloth = m["welded"][(m["welded"] < n0).all(1)]
    report = dict(vertices=len(m["V"]), triangles=len(m["F"]), particles=len(m["S"]), free=int((m["limit"] >= 0.5).sum()), swing=round(float(m["limit"].max()), 1),
                  scale=round(body.scale, 3), chest=round(g.sizes["chest"], 1), hem=round(g.sizes["hem"], 1), hem_z=round(float(g.P[g.ids["body"][-1], 2].mean()), 1),
                  stretch=[round(float(np.percentile(stretch, q)), 2) for q in (1, 50, 99, 100)], least_gap_cm=round(float(body.whole(g.P).min()), 2), through_itself=[*g.tangles, len(through_itself(g.P, cloth))],
                  skin_culled=int((m["skin"] <= 0.1).sum()), skin_drawn_in=int(((m["skin"] > 0.1) & (m["skin"] < 0.9)).sum()), uv_cm=round(m["uv_cm"], 1), marks={k: round(v, 1) for k, v in body.marks.items()})
    return kind, report, m["layout"]


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--weights", required=True)
    p.add_argument("--bodies", default=og.SAVED, help="the folder that has MwhP2 (the fixed bodies' dumps)")
    p.add_argument("--out", required=True)
    p.add_argument("--types", default=",".join(og.TYPES))
    p.add_argument("--npz", action="store_true", help="the arrays too, for the previews and blouse_textures.py")
    p.add_argument("--jobs", type=int, default=4)
    p.add_argument("--quick", type=float, default=1.0, help="a share of the drape's steps, for a draft")
    p.add_argument("--again", action="store_true", help="only finished anew: the drapes are the ones in <out>'s npz files")
    p.add_argument("--sleeves", default=SLEEVES, choices=sorted(HEM_AT), help="tied: gathered into a band under the elbow, a bell from there (round 2); free: round 1's wide sleeve")
    p.add_argument("--neckline", default=NECKLINE, choices=sorted(NECK), help="close: nearer to the neck at the shoulders (round 2); wide: round 1's")
    p.add_argument("--trunk", default=TRUNK, choices=("flank", "hidden", "drawn"), help="flank: the trunk's skin is not drawn under cloth that may move less than 11 cm (round 2); hidden: less than 3.5 cm (its first try); drawn: round 1's")
    p.add_argument("--bell-step", type=int, default=BELL_STEP, choices=(2, 3), help="a simulation row of the bell every so many rows: 2 (round 2) or 3 (coarser, cheaper)")
    p.add_argument("--round", type=int, default=4, choices=(2, 3, 4), help="the state of an earlier round: it sets --cut, --bell-folds, --band-below, --hoop-bend, --body-folds, --wide-cut and "
                   "--wide-side-swing to what they were then, unless they are given. 3: cut to the hips, bells draped from a hanging arm, the sleeves laid flat in straight rows; 2: the flared cut and the bells of round 2; 4: all of it")
    p.add_argument("--wide-cut", default=None, choices=("same", "hips", "straight"), help="the cut of the wide bodies (*_ovw); same: as --cut")
    p.add_argument("--wide-side-swing", type=float, default=None, help="--side-swing of the wide bodies (cm); below 0: the same")
    p.add_argument("--side-swing", type=float, default=SIDE_SWING, help="round 3: the room of the panels' sides, where the arms swing past (cm); 0: the hem's room all round")
    p.add_argument("--cut", default=None, choices=("hips", "straight"), help="straight: side seams straight down from the chest, the front fuller at the yoke (round 4); hips: tapered to the hips (round 3)")
    p.add_argument("--bell-folds", type=float, default=None, help="how high the bell's folds are begun at its hem, cm (round 3: 1.2)")
    p.add_argument("--band-below", type=float, default=None, help="the sleeve's band: cm down the forearm from the elbow (round 3: 4)")
    p.add_argument("--hoop-bend", type=float, default=None, help="the stiffness against folds that run down the cloth, as a share of BENDS (round 3: 1)")
    p.add_argument("--body-folds", type=float, default=None, help="how high the body's folds are begun below the gathers, times round 3's (1)")
    p.add_argument("--body-swing", type=float, default=BODY_SWING, help="how far the hem's middle may leave its place (cm, reference body; the sides: --side-swing); 0: 7")
    p.add_argument("--mend", type=int, default=int(MEND), choices=(0, 1), help="1: drawn from five of the simulation's triangles a vertex, held rows on the drawn cloth, own weights from the yoke on; 0: as before")
    a = p.parse_args()
    # (round 4 changed no rule of round 3's, only these numbers)
    then = dict(cut="hips", bell_folds=1.2, band_below=4.0, hoop_bend=1.0, body_folds=1.0, wide_cut="same", wide_side_swing=-1.0) if a.round < 4 else \
        dict(cut=CUT, bell_folds=BELL_FOLDS, band_below=BAND_BELOW, hoop_bend=HOOP_BEND, body_folds=BODY_FOLDS, wide_cut=WIDE_CUT, wide_side_swing=WIDE_SIDE_SWING)
    for name, value in then.items():
        if getattr(a, name) is None:
            setattr(a, name, value)
    settings = (a.bodies, a.sleeves, a.neckline, a.trunk, a.bell_step, min(a.round, 3), a.side_swing, a.cut, a.bell_folds, a.band_below, a.hoop_bend, a.body_folds, a.wide_cut, a.wide_side_swing, a.mend, a.body_swing)
    start_job(*settings)
    os.makedirs(a.out, exist_ok=True)
    # (the reference body first: its pieces' places are every body's, for one set of textures)
    first = make((og.REFERENCE, None, a.weights, a.out, a.npz, a.quick, a.again))
    results, layout = [first], first[2]
    print(first[0], json.dumps(first[1]), flush=True)
    others = [t for t in a.types.split(",") if t != og.REFERENCE]
    if others:
        with multiprocessing.Pool(min(a.jobs, len(others)), initializer=start_job, initargs=settings) as pool:
            for r in pool.imap_unordered(make, [(t, layout, a.weights, a.out, a.npz, a.quick, a.again) for t in others]):
                results.append(r)
                print(r[0], json.dumps(r[1]), flush=True)
    path = os.path.join(a.out, NAME + "_report.json")
    report = json.load(open(path)) if os.path.exists(path) else {}
    report.update({kind: r for kind, r, _ in results})
    json.dump(report, open(path, "w"), indent=1)


def start_job(bodies, sleeves=SLEEVES, neckline=NECKLINE, trunk=TRUNK, bell_step=BELL_STEP, round_=ROUND, side_swing=SIDE_SWING, cut_=None, bell_folds=None, band_below=None, hoop_bend=None, body_folds=None, wide_cut=None, wide_side_swing=None, mend=MEND, body_swing=BODY_SWING):
    global BODY_SWING, MEND, WIDE_CUT, WIDE_SIDE_SWING, SLEEVES, NECKLINE, TRUNK, BELL_STEP, ROUND, SIDE_SWING, CUT, BELL_FOLDS, BAND_BELOW, HOOP_BEND, BODY_FOLDS
    HOOP_BEND, BODY_FOLDS = HOOP_BEND if hoop_bend is None else hoop_bend, BODY_FOLDS if body_folds is None else body_folds
    og.SAVED, SLEEVES, NECKLINE, TRUNK, BELL_STEP, ROUND, SIDE_SWING = bodies, sleeves, neckline, trunk, bell_step, round_, side_swing
    WIDE_CUT, WIDE_SIDE_SWING = wide_cut or WIDE_CUT, WIDE_SIDE_SWING if wide_side_swing is None else wide_side_swing
    MEND, BODY_SWING = bool(mend), body_swing
    CUT, BELL_FOLDS, BAND_BELOW = cut_ or CUT, BELL_FOLDS if bell_folds is None else bell_folds, BAND_BELOW if band_below is None else band_below


if __name__ == "__main__":
    # (blouse_finish imports this file as a module: run as that module, one set of constants)
    import blouse
    blouse.main()