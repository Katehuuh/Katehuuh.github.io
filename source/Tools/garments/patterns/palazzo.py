"""Wide-leg trousers that hang from the hips (Docs/CYCLE7A.md, "Wardrobe"; cycle 8): our own design, made here, no part of it from anyone else's garment.
Slot Bottom. For each of the 18 fixed body types:

  1. a pattern: four panels (a front and a back to a leg). A panel's rows are its weft: from the waistband to the hips they are half rings round the body's hull,
     fitted; at the hips the ring stops going in (hung, not wrapped) and is from there down the leg's own tube, flat on the inner side and a little wider at the hem.
     The two halves meet in the crotch curve (centre front, under the body, centre back), which is drawn, not simulated; below its lowest point a leg's panels
     close round in the inseam
  2. draped: own_garments.py's cloth relaxation, a half at a time, on the body with its leg stood upright (the fixed bodies stand with their feet apart: the
     tube is cut round the leg, not round the plumb line) and the middle plane as a wall, so a leg's cloth lies on its own leg and on its own side
  3. finished: a pressed crease down the front and the back of each leg, the waist's edge and the hems folded in (thickness, a facing), the panels laid out as
     cut for the textures, skin weights of its own for what hangs (thigh above the knee, lower leg under it), a coarser simulation mesh with how far each point
     may swing (less at the inseam, nothing at the crotch), and per body vertex how the skin under it is drawn

  python palazzo.py --weights <prefix of an mwh.outfitdump> --out <folder> [--saved <the project's Saved>] [--types f_med_nrw,...] [--npz] [--jobs 6]

Needs numpy, scipy and numba, and own_garments.py beside this folder (its body fields, drape and file format: FOwnGarmentFile in MwhWardrobeData
-Mode=OwnGarments). Writes PalazzoTrousers_<type>.mwhg, and with --npz the arrays for palazzo_view.py and palazzo_textures.py."""
import argparse
import json
import multiprocessing
import os
import sys

import numpy as np
from scipy import ndimage
from scipy.interpolate import RegularGridInterpolator
from scipy.sparse import coo_matrix, csc_matrix, diags
from scipy.sparse.csgraph import dijkstra
from scipy.sparse.linalg import splu
from scipy.spatial import cKDTree

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))
import own_garments as og  # noqa: E402

NAME = "PalazzoTrousers"
MB, MF = 38, 34                 # columns of a back and of a front panel: column 0 the inseam (the centre back above the crotch), MB the side seam, MB + MF the inseam again
M = MB + MF
CREASE = (MB // 2, MB + MF // 2)
PARTS = (0, CREASE[0], MB, CREASE[1], M)      # a row's four lengths: inseam, back crease, side seam, front crease, inseam
SIM_STEP = 4                    # the simulation mesh: every fourth column (every third, and rows 3 cm apart: 1103 particles for 683, and twice the sharp folds in motion)
THICKNESS = 0.5                 # cm the cloth is kept over the body's field as it settles
ROWS_YOKE, ROWS_FORK, ROWS_LEG = 9, 11, 56
FREE = ROWS_YOKE + 4            # the last row that is fitted: the widest of the hips; the cloth hangs from there
RC = ROWS_YOKE + ROWS_FORK      # the first row that is closed round the leg: the crotch point's
ROWS = RC + ROWS_LEG + 1
# (its rows: from a little over where the cloth is free, some 3 to 4 cm apart; the crotch point's is one of them. The same for every type)
SIM_ROWS = (FREE - 3, FREE, FREE + 3, RC, RC + 2, RC + 4) + tuple(range(RC + 8, ROWS, 4))
BAND_ROWS = 4
BONES = ["pelvis", "spine_01", "spine_02", "spine_03", "thigh_l", "thigh_r", "calf_l", "calf_r"]
smooth = og.smooth


def joint_of(name):
    """The bone of BONES a body bone's skin goes with (its helper joints with the joint they hang from; a foot with its lower leg: the hem is the calf's)"""
    side = name[-2:] if name[-2:] in ("_l", "_r") else ""
    if side and name.startswith("thigh"):
        return BONES.index("thigh" + side)
    if side and name.startswith(("calf", "foot", "ball", "bigtoe", "indextoe", "middletoe", "ringtoe", "littletoe")):
        return BONES.index("calf" + side)
    if name in BONES:
        return BONES.index(name)
    return BONES.index("spine_03") if name.startswith(("spine_04", "spine_05", "clavicle", "neck", "head", "upperarm", "lowerarm", "hand")) else 0


def odd_smooth(p, sigma):
    """A polyline smoothed, its two ends kept where they are (padded with its own point reflection)"""
    n = int(3 * sigma) + 1
    q = ndimage.gaussian_filter1d(np.concatenate([2 * p[0] - p[n:0:-1], p, 2 * p[-1] - p[-2:-n - 2:-1]]), sigma, axis=0, mode="nearest")
    return q[n:-n]


def resample(p, count):
    """A polyline as count segments of one length, and that whole length"""
    d = np.concatenate([[0], np.cumsum(np.linalg.norm(np.diff(p, axis=0), axis=1))])
    t = np.linspace(0, d[-1], count + 1)
    return np.stack([np.interp(t, d, p[:, k]) for k in range(p.shape[1])], 1), d[-1]


class Cut:
    """The heights and measures of the trousers on one body (cm)"""

    def __init__(self, marks, scale, crotch_y, lean):
        self.scale = scale
        self.band = 4.0 * scale
        # the waistband's upper edge: where the wardrobe's other trousers have theirs, a little under the waist. (At 0.62 of the way it lay 4.1 to 5.0 cm lower than the
        # Slacks' and the Shorts' on every body, and a shirt that ends at the waist left a strip of bare back over it)
        rise = marks["waist"] - marks["hip"]
        self.top = marks["hip"] + 0.82 * rise
        self.fork = marks["crotch"] + 8.5 * scale                              # from here down the back's crotch curve goes in under the body
        self.fork_front = marks["crotch"] + 2.6 * scale                        # the front's: later (the body is full there) and shorter
        self.point = marks["crotch"] - 3.2 * scale                             # the crotch point: where the four seams meet
        self.point_y = crotch_y
        self.hem = 7.5 * scale
        self.gap = 0.4                                                         # a leg's inner side from the middle plane
        self.flare = 0.9 * scale                                               # how much further out the hem's ring is than the hips' (its width is in the folds)
        self.lean = lean                                                       # cm a leg goes outward a cm down: the body's stance
        band = self.top - (marks["hip"] + 0.62 * rise - self.fork) * BAND_ROWS / ROWS_YOKE    # (the band's own height is as it was: the yoke under it got the rise)
        self.z = np.concatenate([np.linspace(self.top, band, BAND_ROWS + 1), np.linspace(band, self.fork, ROWS_YOKE - BAND_ROWS + 1)[1:], np.linspace(self.fork, self.point, ROWS_FORK + 1)[1:],
                                 np.linspace(self.point, self.hem, ROWS_LEG + 1)[1:]])
        self.z[BAND_ROWS + 1] = self.z[BAND_ROWS] - 0.22 * scale               # (the band's lower edge is a step, not a slope)
        self.ease_band, self.ease = 0.6, 0.75
        self.slack = 0.012                                                     # the leg's cloth is this much wider than its drawn ring, from the thigh down
        self.fold = 4.9 * scale                                                # the height of a leg's folds at the hem (at 3.2, six wide ones, a leg stood like a cone)
        self.uneven = 0.75 * scale                                             # the hem rises and drops by as much with the folds: cloth that stands out hangs less low
        # how far a point may leave its skinned place: on the thigh and at the hem. (30 all the way down from mid thigh, as a skirt has, let a bent leg's cloth slide up over the
        # knee and stay there, the shin bare; at 12 it stood in folds behind the knee, twice as many as with little room above it)
        self.swing_thigh, self.swing = 4.0 * scale, 14.0 * scale
        self.free_over = 26.0 * scale

    def shear(self, z):
        return self.lean * np.maximum(self.point - z, 0.0)

    def end_y(self, z, y_from, start):
        """Where the crotch curve is at a height: a quarter of an ellipse from (y_from, start) in and down to the crotch point"""
        t = np.clip((start - z) / (start - self.point), 0.0, 1.0)
        return self.point_y + (y_from - self.point_y) * np.sqrt(1.0 - t * t)


def stance(pos, tris, skin, marks, scale):
    """How far the left leg goes outward per cm down (the fixed bodies stand with their feet apart), and where the crotch is front to back"""
    trunk = tris[(skin.arm[tris] < 0.5).all(1)]
    leg = trunk[(skin.leg["l"][trunk] > 0.5).all(1)]
    centre = []
    for z in (marks["crotch"] - 1.0, 12.0 * scale):
        p = og.slice_points(pos, leg, z)
        centre.append(0.5 * (p[:, 0].min() + p[:, 0].max()))
    return (centre[1] - centre[0]) / (marks["crotch"] - 1.0 - 12.0 * scale)


def flutes_of(seed):
    """The folds a leg hangs in, as drawn: (column at the hem, half width in columns, how far down the leg it begins 0..1, height, columns it wanders on its way
    down). One at each pressed crease from the hips on; the others where the cloth has room: the side, the seat's side, less on the inner side"""
    rng = np.random.default_rng(seed)
    out = [(CREASE[0], 4.6, 0.0, 0.85, 0.0), (CREASE[1], 4.4, 0.0, 0.9, 0.0)]
    for column, begins, height in ((8.0, 0.34, 0.45), (30.0, 0.06, 1.0), (43.5, 0.14, 0.95), (65.0, 0.30, 0.5)):
        out.append((column + rng.uniform(-1.3, 1.3), 4.7 + rng.uniform(-0.5, 0.7), begins + rng.uniform(-0.06, 0.10), height * rng.uniform(0.85, 1.1), rng.uniform(-2.5, 2.5)))
    return out


def fold_of(flutes, down):
    """How far out of its smooth ring the cloth lies at each column (1: a whole fold's height), at a share of the way down the leg"""
    c = np.arange(M + 1, dtype=float)
    h = np.zeros(M + 1)
    for column, half, begins, height, wander in flutes:
        d = np.abs((c - (column - wander * (1.0 - down)) + 0.5 * M) % M - 0.5 * M)
        # (a fold is narrow where it begins and opens on its way down)
        grown = smooth((down - begins) / 0.62)
        h += height * grown * np.cos(0.5 * np.pi * np.clip(d / (half * (0.75 + 0.25 * grown)), 0, 1)) ** 2
    return h - 0.42 * h.mean() / max(h.max(), 1e-6) * h.max()


def at_length(p, d, where):
    return np.stack([np.interp(where, d, p[:, k]) for k in range(p.shape[1])], 1)


def spaced(p, marks):
    """A row's outline (dense, from the inseam round the side to the inseam) as its M + 1 points: each of the four parts between the marks (their lengths along
    the outline) in even steps; and the parts' lengths"""
    d = np.concatenate([[0], np.cumsum(np.linalg.norm(np.diff(p, axis=0), axis=1))])
    marks = [0.0] + list(marks) + [d[-1]]
    where = np.concatenate([np.linspace(marks[k], marks[k + 1], PARTS[k + 1] - PARTS[k] + 1)[1 if k else 0:] for k in range(4)])
    return at_length(p, d, where), np.diff(marks)


def rounded(p, turns):
    """The outline with its corners rounded: smoothed by 1.4 cm all over and by up to 3.4 cm round each turn (index, how much 0..1); its ends stay (0.2 cm a sample)"""
    fine, wide = odd_smooth(p, 7.0), odd_smooth(p, 17.0)
    share = np.zeros(len(p))
    for at, much in turns:
        share = np.maximum(share, much * np.exp(-0.5 * ((np.arange(len(p)) - at) * 0.2 / 5.0) ** 2))
    return fine + (wide - fine) * share[:, None]


def design_rows(fields, cut, marks, middle, seed):
    """The left half's rows as drawn (the leg upright): [row][column] points, and per row its four parts' widths as cut (cm a column). middle: how far forward the
    body itself is in the middle plane by height"""
    scale = cut.scale
    first = fields.ring(marks["hip"], 3.0, 0.0)
    second = fields.ring(marks["waist"], 3.0, 0.0)
    cy = 0.5 * float(np.mean([first[og.N // 4] - first[3 * og.N // 4], second[og.N // 4] - second[3 * og.N // 4]])) + 3.0
    full = 2.0 * np.pi * np.arange(360) / 360
    low = marks["crotch"] + 1.0
    # (hung, not wrapped: a ring never goes in under the one above it)
    fitted = [r for r in range(ROWS) if cut.z[r] > low]
    levels = [cut.z[r] for r in fitted] + [low]
    ease = np.where(np.arange(len(levels)) < BAND_ROWS, cut.ease_band, cut.ease)
    rings = np.array([fields.ring(z, cy, e, angles=full) for z, e in zip(levels, ease)])
    for r in range(1, len(rings)):
        rings[r] = np.maximum(rings[r], rings[r - 1] - 0.04)
    # (evened down the body, more so from the hips on: cloth goes over from fitted to hung without a ledge)
    near, far = (ndimage.gaussian_filter(rings, (s, 4.0), mode=("nearest", "wrap")) for s in (1.2, 3.2))
    rings = near + (far - near) * smooth((np.arange(len(rings)) - BAND_ROWS - 3) / 8.0)[:, None]
    half = (270 + np.arange(181)) % 360          # from the centre back round the left side to the centre front
    a = np.linspace(-0.5 * np.pi, 0.5 * np.pi, 181)
    flutes = flutes_of(seed)
    P = np.zeros((ROWS, M + 1, 3))
    wide = np.zeros((ROWS, 4))
    back_y, front_y = cy - rings[len(fitted) - 1, 270], cy + rings[len(fitted) - 1, 90]
    outlines, sides = [], []
    for r, z in enumerate(cut.z):
        ring = rings[r, half] if r < len(fitted) else rings[-1, half] + cut.flare * (low - z) / (low - cut.hem)
        arc = np.stack([ring * np.cos(a), cy + ring * np.sin(a)], 1)
        out = np.where(arc[:, 0] >= cut.gap)[0]
        i0, i1 = out[0], out[-1]
        corner = []
        for i, j in ((i0 - 1, i0), (i1 + 1, i1)):
            t = (cut.gap - arc[i, 0]) / max(arc[j, 0] - arc[i, 0], 1e-9)
            corner.append(arc[i] + t * (arc[j] - arc[i]))
        # (the inner side: straight in the leg's own plane to the inseam, or, over the crotch point, the flap that goes to the crotch curve in the middle plane)
        ends, turn = [], []
        for k, (y_from, start) in enumerate(((back_y, cut.fork), (front_y, cut.fork_front))):
            # (in front the two legs lie flush along the seam for a hand's breadth under the fork and part from there down: rounded at once, the fork was a pit)
            turn.append(float(smooth((start + 1.0 - z) / (start + 1.0 - cut.point + (14.0 * scale if k == 1 else 0.0)))))
            if r >= RC:
                ends.append(np.array([cut.gap, cut.point_y]))
            elif z >= start:
                ends.append(np.array([0.0, arc[0 if k == 0 else -1, 1]]))
            else:
                y = cut.end_y(z, y_from, start)
                if k == 1 and z > marks["crotch"]:
                    y = max(y, float(np.interp(z, *middle)) + 0.7)
                ends.append(np.array([0.0, max(y, corner[0][1] + 0.05) if k == 0 else min(y, corner[1][1] - 0.05)]))
        flat_b = np.linspace(ends[0], corner[0], max(int(np.linalg.norm(corner[0] - ends[0]) / 0.25), 2))
        flat_f = np.linspace(corner[1], ends[1], max(int(np.linalg.norm(corner[1] - ends[1]) / 0.25), 2))
        line = np.concatenate([flat_b, arc[i0:i1 + 1], flat_f])
        count = max(int(resample(line, 2)[1] / 0.2), 24)
        long_b, long_f = (np.linalg.norm(np.diff(x, axis=0), axis=1).sum() for x in (flat_b, flat_f))
        line = resample(line, count)[0]
        line = rounded(line, ((long_b / 0.2, turn[0]), (count - long_f / 0.2, turn[1])))
        d = np.concatenate([[0], np.cumsum(np.linalg.norm(np.diff(line, axis=0), axis=1))])
        outlines.append((line, d))
        sides.append(int(np.argmax(line[:, 0] - 0.15 * np.abs(line[:, 1] - cy))))
    # (the creases: a leg panel's middle from the crotch down, and straight up its grain from there to the waistband)
    line, d = outlines[RC]
    side = sides[RC]
    mid = [np.interp(0.5 * d[side], d, line[:, 0]), np.interp(0.5 * (d[side] + d[-1]), d, line[:, 0])]
    for r, z in enumerate(cut.z):
        (line, d), side = outlines[r], sides[r]
        if r >= RC:
            crease = 0.5 * d[side], 0.5 * (d[side] + d[-1])
        else:
            crease = np.interp(mid[0], line[:side + 1, 0], d[:side + 1]), np.interp(-mid[1], -line[side:, 0], d[side:])
        row, parts = spaced(line, (crease[0], d[side], crease[1]))
        down = float(np.clip((cut.point - z) / (cut.point - cut.hem), 0.0, 1.0))
        if down > 0:
            # (the folds; their cloth shared evenly along each part)
            n = np.roll(row[:M], -1, 0) - np.roll(row[:M], 1, 0)
            n = np.stack([n[:, 1], -n[:, 0]], 1)
            n /= np.maximum(np.linalg.norm(n, axis=1, keepdims=True), 1e-9)
            row = row + np.concatenate([n, n[:1]]) * (cut.fold * fold_of(flutes, down))[:, None]
            row[:, 0] = np.maximum(row[:, 0], cut.gap)
            e = np.concatenate([[0], np.cumsum(np.linalg.norm(np.diff(row, axis=0), axis=1))])
            row, parts = spaced(row, e[list(PARTS[1:4])])
        P[r, :, :2] = row
        P[r, :, 2] = z
        loose = 1.0 + cut.slack * smooth((cut.fork - z) / (12.0 * scale))
        wide[r] = parts / np.diff(PARTS) * loose
    return P, wide, cy


def links_of(ids, wide, tall, drawn):
    """The cloth's links (a, b, rest length, stiffness as own_garments' drape reads it: below zero a bend, which only pushes)"""
    a, b, rest, stiff = [], [], [], []

    def add(x, y, length, k):
        a.append(np.asarray(x).ravel()); b.append(np.asarray(y).ravel())
        rest.append(np.broadcast_to(length, np.asarray(x).shape).ravel()); stiff.append(np.full(np.asarray(x).size, k))
    w = np.repeat(wide, np.diff(PARTS), 1)          # [row][segment]
    add(ids[:, :-1], ids[:, 1:], w, 1.0)
    # (pressed and steamed cloth keeps its shape: chords along and down the panels as drawn, firm where it is cut to the body, soft further down the leg)
    firm = 0.60 - 0.52 * smooth((np.arange(ROWS) - RC) / 14.0)
    for step in (2, 5, 9):
        for r in range(ROWS):
            i = np.arange(M + 1 - step) if r < RC else np.arange(M)
            k = i + step if r < RC else (i + step) % M
            add(ids[r, i], ids[r, k], np.linalg.norm(drawn[r, k] - drawn[r, i], axis=1), firm[r])
    # (down the columns; a closed row's last column is its first)
    cols = np.where(np.arange(ROWS - 1)[:, None] < RC, M + 1, M) > np.arange(M + 1)[None]
    down = np.concatenate([np.zeros((1, M + 1)), np.cumsum(tall[:-1], 0)])
    add(ids[:-1][cols], ids[1:][cols], tall[:-1][cols], 1.0)
    for step, k in ((2, 0.10), (4, 0.15), (7, 0.15)):
        m = cols[:ROWS - step]
        add(ids[:-step][m], ids[step:][m], 0.985 * (down[step:] - down[:-step])[m], -k)
    # (a leg hangs from the hips seventy rows down: without links that reach further than a row the relaxation leaves it 4 cm too long)
    for step in (5, 11, 23, 47):
        m = cols[:ROWS - step].copy()
        m[:RC + 1] = False
        add(ids[:-step][m], ids[step:][m], (down[step:] - down[:-step])[m], 1.0)
    # (across: as drawn and stiff where the panels are cut to the body: their columns run aslant to the crotch curve, and must not straighten under the leg's weight;
    # square to the grain below)
    skew = np.sqrt(tall[:-1, :-1] * tall[:-1, 1:] + w[:-1] * w[1:])
    for x, y, i, j in ((slice(None, -1), slice(1, None), 0, 1), (slice(1, None), slice(None, -1), 1, 0)):
        near = np.linalg.norm(drawn[1:, y] - drawn[:-1, x], axis=2)
        add(ids[:RC + 1, x], ids[1:RC + 2, y], near[:RC + 1], 0.9)
        add(ids[RC + 1:-1, x], ids[RC + 2:, y], skew[RC + 1:], 0.25)
    return [np.concatenate(x) for x in (a, b, rest, stiff)]


def half_ids():
    """A half's points: [row][column 0..M]; an open row has all of them, a closed row's last is its first"""
    ids = np.zeros((ROWS, M + 1), np.int64)
    n = 0
    for r in range(ROWS):
        count = M + 1 if r < RC else M
        ids[r, :count] = n + np.arange(count)
        if r >= RC:
            ids[r, M] = ids[r, 0]
        n += count
    return ids, n


def drape_half(fields, wall, cut, marks, middle, seed, steps):
    """The left half hung on the body (the leg upright)"""
    P, wide, cy = design_rows(fields, cut, marks, middle, seed)
    ids, count = half_ids()
    flat = np.zeros((count, 3))
    flat[ids] = P
    # (a column's own lengths: the rows are as far apart as the body is long there, which is not the same at the side as at the crotch curve)
    tall = np.concatenate([np.linalg.norm(np.diff(P, axis=0), axis=2), np.zeros((1, M + 1))])
    # (down the leg as drawn, where a fold opens a little more than the height: at the height alone the cloth stood in fine ripples across the folds)
    tall[RC + 2:-1] = np.maximum(tall[RC + 2:-1], -np.diff(cut.z)[RC + 2:, None])
    held = np.zeros((ROWS, M + 1), bool)
    # (the waistband, and behind, in the small of the back, to the top of the seat; the crotch curve)
    behind = smooth((MB * 0.75 - np.arange(M + 1)) / (MB * 0.5))
    held[:] = np.arange(ROWS)[:, None] < BAND_ROWS + 1 + 3 * behind[None]
    held[:RC, 0] = held[:RC, M] = True
    # (a finger's breadth on both sides of the crotch curve and of the crotch point: the seams there are taped, one point would be drawn out by the leg's weight)
    held[ROWS_YOKE + 2:RC + 3, :3] = held[ROWS_YOKE + 2:RC + 3, M - 2:] = True
    fixed = np.zeros(count, bool)
    fixed[ids[held]] = True
    out = og.drape(flat, fixed, links_of(ids, wide, tall, P), wall, THICKNESS, steps)
    # (what the cloth moved, without its small ripples: the drawn folds stay as they are)
    move = (out - flat)[ids]
    # (along the open rows, round the closed ones; then down the columns, over the crotch point's row too)
    low = ndimage.gaussian_filter1d(move[RC:, :M], 1.6, axis=1, mode="wrap")
    move = np.concatenate([ndimage.gaussian_filter1d(move[:RC], 1.6, axis=1, mode="nearest"), np.concatenate([low, low[:, :1]], 1)])
    # (the leg's rows evened over more of them: it settles in fine ripples across the folds, which no cloth has that hangs by its own weight)
    near, far = (ndimage.gaussian_filter1d(move, s, axis=0, mode="nearest") for s in (2.0, 6.0))
    move = (near + (far - near) * smooth((np.arange(ROWS) - RC - 2) / 8.0)[:, None, None]) * np.where(held, 0.0, 1.0)[..., None]
    out = flat.copy()
    out[ids] += move
    moved = fields.off_skin(out, 0.55)
    # (the middle plane's points stay in it: both halves have them)
    middle = np.zeros(count, bool)
    middle[ids[:RC, 0]] = middle[ids[:RC, M]] = middle[ids[RC, 0]] = True
    out = np.where(middle[:, None], out, moved)
    # (thighs that touch: each leg's cloth stays on its own side of the middle)
    low = np.zeros(count, bool)
    low[ids[RC + 1:]] = True
    out[low, 0] = np.maximum(out[low, 0], 0.15)
    return out[ids], wide, tall, cy


def press(P, cut):
    """A crease down the front and the back of a leg: the cloth's ridge where it was pressed, 4 mm high and two columns wide. And the waistband: two layers and
    their lining, 2 mm proud of the cloth sewn under it"""
    out = P.copy()
    d = P[:BAND_ROWS + 1] - np.array([0.0, P[0, :, 1].mean(), 0.0])
    d[..., 2] = 0.0
    out[:BAND_ROWS + 1] += 0.2 * d / np.maximum(np.linalg.norm(d, axis=2, keepdims=True), 1e-6)
    out[:, (0, M), 0] = P[:, (0, M), 0]
    for column, last in zip(CREASE, (FREE, BAND_ROWS + 1)):
        for r in range(last, ROWS):
            row = P[r, :M] if r >= RC else P[r]
            n = len(row)
            i = np.array([column - 1, column + 1]) % n if r >= RC else np.array([column - 1, column + 1])
            t = row[i[1]] - row[i[0]]
            normal = np.array([t[1], -t[0], 0.0]) / max(np.hypot(t[0], t[1]), 1e-9)
            rise = 0.42 * smooth((r - last + 1) / 7.0)
            for k, share in ((-2, 0.05), (-1, 0.30), (0, 1.0), (1, 0.30), (2, 0.05)):
                out[r, column + k] += normal * rise * share
    out[RC:, M] = out[RC:, 0]
    return out


def soft_fork(P):
    """In front the cloth stays one sheet from the corner of one leg to the other's down to the last row over the fork, and turns in under the body there. (Along the crotch curve
    as cut it went in over four rows: a pit, 5 cm deep between heavy thighs, a dark dot from the front.) P [side][row][column]: the middle line is both halves' last column"""
    wide, corner = 12, 9
    sheet = np.concatenate([P[0, :RC, M - wide:M + 1], P[1, :RC, M - 1:M - wide - 1:-1]], 1)      # (left to right over the middle)
    row, c = np.arange(RC)[:, None], np.arange(-wide, wide + 1)[None] / corner
    share = smooth((row - RC + 9) / 4.0) * smooth((1.0 - np.abs(c)) / 0.35 + 0.15) * (np.abs(c) < 1)
    left, right = sheet[:, wide - corner][:, None], sheet[:, wide + corner][:, None]
    flat = left + (right - left) * (0.5 + 0.5 * np.clip(c, -1, 1))[..., None]
    # (a little hollow, more so towards the fork)
    flat[..., 1] -= (0.3 + 1.1 * smooth((row - RC + 6) / 5.0)) * (1.0 - np.clip(np.abs(c), 0, 1) ** 2)
    flat[..., 1] = np.maximum(flat[..., 1], sheet[..., 1])
    flat[..., 2] = sheet[..., 2]
    sheet = sheet + (flat - sheet) * share[..., None]
    even = ndimage.gaussian_filter(sheet, (0.9, 1.6, 0), mode="nearest")
    sheet = sheet + (even - sheet) * (smooth((row - RC + 10) / 4.0) * np.clip((wide / corner - np.abs(c)) / 0.4, 0, 1))[..., None]
    sheet[:, wide, 0] = 0.0
    P[0, :RC, M - wide:M + 1] = sheet[:, :wide + 1]
    P[1, :RC, M - wide:M + 1] = sheet[:, 2 * wide:wide - 1:-1]


def uneven_hem(P, cut, seed):
    """The hem is not level: up where a fold stands out, down between two, and a slow way round of its own; from the knee down, growing"""
    fold = fold_of(flutes_of(seed), 1.0)
    c = 2.0 * np.pi * np.arange(M + 1) / M
    rise = 0.75 * (fold - fold.mean()) / max(np.abs(fold - fold.mean()).max(), 1e-6) + 0.25 * np.sin(c + 0.13 * seed)
    down = np.clip((cut.point - cut.z) / (cut.point - cut.hem), 0.0, 1.0)
    out = P.copy()
    out[..., 2] += cut.uneven * smooth((down - 0.45) / 0.55)[:, None] * rise[None]
    return out


def body_in_front(fields, pos, tris, skin, marks, scale):
    """The body to lie on: own_garments' solid (the trunk's hull, each leg's own), but over the crotch as far forward as the skin itself at each distance from the
    middle, not the hull's bridge from thigh to thigh. And (heights, how far forward the skin is in the middle plane)"""
    trunk = tris[(skin.arm[tris] < 0.5).all(1)]
    full = fields.solid.values < 0.0
    heights, front = [], []
    for k, z in enumerate(fields.z):
        if not marks["crotch"] < z < marks["crotch"] + 9.0 * scale:
            continue
        p = og.slice_points(pos, trunk, z)
        line = np.array([p[np.abs(p[:, 0] - x) < 0.8, 1].max() if (np.abs(p[:, 0] - x) < 0.8).any() else -99.0 for x in fields.x])
        full[:, :, k] = (fields.hull.values[:, :, k] < 0.0) & (fields.y[None] <= line[:, None])
        heights.append(z); front.append(line[np.argmin(np.abs(fields.x))])
    return fields.distance(full.astype(np.float32), 0.7), (np.array(heights), np.array(front))


def build(fields, cut, marks, body, steps):
    """Both halves in the body's own pose: [side][row][column][3], the pattern's widths and row heights, and how far the cloth is from the body"""
    solid, middle = body_in_front(fields, *body, marks, cut.scale)
    x, z = fields.x[:, None, None], fields.z[None, None, :]
    # (the middle plane, under the crotch point: the other leg's side is no place for this leg's cloth)
    wall = np.minimum(solid.values, x - (cut.gap - THICKNESS) + 4.0 * np.maximum(z - cut.point, 0.0))
    wall = RegularGridInterpolator((fields.x, fields.y, fields.z), wall.astype(np.float64), bounds_error=False, fill_value=20.0)
    halves, gaps = [], []
    for side, seed in enumerate((23, 41)):
        P, wide, tall, cy = drape_half(fields, wall, cut, marks, middle, seed, steps)
        if side == 1:
            # (both halves have the first's middle line)
            P[:RC, 0], P[:RC, M], P[RC, 0], P[RC, M] = halves[0][:RC, 0], halves[0][:RC, M], halves[0][RC, 0], halves[0][RC, 0]
        gaps.append(solid(P.reshape(-1, 3)).reshape(ROWS, M + 1))
        halves.append(P)
    out = []
    for side, P in enumerate(halves):
        P = uneven_hem(press(P, cut), cut, (23, 41)[side])
        P[..., 0] += cut.shear(P[..., 2])
        if side == 1:
            P[..., 0] *= -1.0
        out.append(P)
    out = np.array(out)
    soft_fork(out)
    return out, wide, tall, np.array(gaps), cy


def smooth_near(S, grid, places):
    """Per drawn vertex five triples of particles and their weights (the shader's most). On one simulation triangle, 4 to 5 cm wide, a fold is drawn in flat facets with a sawtooth
    where it is sharp; these five are a cubic B-spline along the simulation's rows and columns: the vertex's own triangle, and one of twice the width to each side of it, across and
    down. Every triple gives the vertex its own place at rest, so the cut is the same. S: particles; grid [side][row][column]: their indices; places: (side, row, column) of each
    vertex, rows and columns as fractions of the grid"""
    rows, cols = grid.shape[1:]
    closed = grid[:, :, 0] == grid[:, :, -1]

    def particle(side, i, j):
        if not 0 <= i < rows:
            return -1
        if closed[side, i]:
            return int(grid[side, i, j % (cols - 1)])
        return int(grid[side, i, j]) if 0 <= j < cols else -1

    def triple(side, r, c, i0, i1, j0, j1):
        """The half of the block (i0..i1 rows, j0..j1 columns) the place lies in, cut as the simulation's cells are"""
        a, b, e, d = particle(side, i0, j0), particle(side, i0, j1), particle(side, i1, j1), particle(side, i1, j0)
        if min(a, b, e, d) < 0:
            return None
        x, y = (c - j0) / (j1 - j0), (r - i0) / (i1 - i0)
        if (i0 + j0) % 2 == 0:
            t = (a, b, e) if x >= y else (a, e, d)
        else:
            t = (a, b, d) if x + y <= 1.0 else (b, e, d)
        if len(set(t)) < 3 or np.linalg.norm(np.cross(S[t[1]] - S[t[0]], S[t[2]] - S[t[0]])) < 1.0:
            return None
        return t if side == 0 else (t[0], t[2], t[1])
    near, weight = np.zeros((len(places), 5, 3), np.int64), np.zeros((len(places), 5))
    for v, (side, r, c) in enumerate(places):
        side, i, j = int(side), int(np.clip(np.floor(r), 0, rows - 2)), int(np.clip(np.floor(c), 0, cols - 2))
        t, u = r - i, c - j
        own = triple(side, r, c, i, i + 1, j, j + 1)
        if own is None:
            weight[v] = -1.0
            continue
        near[v] = own
        weight[v, 0] = 1.0
        for k, (block, w) in enumerate((((i - 1, i + 1, j, j + 1), (1.0 - t) ** 2 / 3.0), ((i, i + 2, j, j + 1), t * t / 3.0),
                                        ((i, i + 1, j - 1, j + 1), (1.0 - u) ** 2 / 3.0), ((i, i + 1, j, j + 2), u * u / 3.0)), 1):
            more = triple(side, r, c, *block)
            if more is not None:
                near[v, k], weight[v, k] = more, w
                weight[v, 0] -= w
    return near, weight


def weights_of(flat, q, weld, row_of, col_of, side_of, under, crotch_cm, cut, marks):
    """The hanging part's own skin weights [point][BONES]: under the crotch a leg's cloth goes with that leg (the thigh over the knee, the lower leg under it), on the hips with
    the body's skin, and between them, round the crotch, as evenly as the cloth allows: a sheet held at those two and free in between, over both halves at once. (Each half
    smoothed by itself gave the middle line to the right thigh: the left side's three centimetres beside it were pulled out to 22 in the Run.)"""
    scale = cut.scale
    z = flat[:, 2]
    leg = np.zeros((len(flat), len(BONES)))
    calf = smooth(0.5 + (marks["knee"] - z) / (34.0 * scale))
    for side in range(2):
        mine = side_of == side
        leg[mine, BONES.index("thigh_" + "lr"[side])] = 1.0 - calf[mine]
        leg[mine, BONES.index("calf_" + "lr"[side])] = calf[mine]
    below = smooth((cut.point + 2.0 * scale - z) / (12.0 * scale))
    on_leg = smooth((cut.point - z) / (20.0 * scale)) ** 2 * 0.5
    on_body = (1.0 - below) * smooth((crotch_cm - 3.0 * scale) / (12.0 * scale)) * 0.02 + np.where(row_of <= BAND_ROWS, 0.5, 0.0)
    hold = on_leg + on_body + 1e-6
    e = np.concatenate([q[:, [0, 1]], q[:, [1, 2]], q[:, [2, 3]], q[:, [3, 0]]])
    e = np.unique(np.sort(e[e[:, 0] != e[:, 1]], 1), axis=0)
    n = len(flat)
    near = coo_matrix((np.ones(2 * len(e)), (np.concatenate([e[:, 0], e[:, 1]]), np.concatenate([e[:, 1], e[:, 0]]))), shape=(n, n)).tocsr()
    sheet = csc_matrix(diags(np.asarray(near.sum(1)).ravel() + hold) - near)
    own = splu(sheet).solve(on_leg[:, None] * leg + on_body[:, None] * under + 1e-6 * under)
    own = np.maximum(own, 0.0)
    return own / np.maximum(own.sum(1, keepdims=True), 1e-6)


def finish(P, wide, tall, cut, body, layout=None):
    """The render mesh, the simulation mesh, the weights and the skin under it, as own_garments' finish gives them"""
    pos, tris, skin, marks = body
    scale = cut.scale
    tall = tall[:, MB]
    ids, count = half_ids()
    weld = np.stack([ids, ids + count])
    # (the two halves are one cloth in the crotch curve)
    weld[1, :RC, 0], weld[1, :RC, M], weld[1, RC, 0], weld[1, RC, M] = weld[0, :RC, 0], weld[0, :RC, M], weld[0, RC, 0], weld[0, RC, 0]
    used, weld = np.unique(weld, return_inverse=True)
    weld = weld.reshape(2, ROWS, M + 1)
    flat = np.zeros((len(used), 3))
    flat[weld] = P
    row_of = np.zeros(len(used), np.int64)
    row_of[weld] = np.arange(ROWS)[None, :, None]
    col_of = np.zeros(len(used), np.int64)
    col_of[weld] = np.arange(M + 1)[None, None, :]
    side_of = np.zeros(len(used), np.int64)
    side_of[weld[1]] = 1
    side_of[weld[0]] = 0
    q = []
    for side in range(2):
        w = weld[side]
        a, b, e, d = w[:-1, :-1], w[:-1, 1:], w[1:, 1:], w[1:, :-1]
        q.append(np.stack([a, b, e, d] if side == 0 else [b, a, d, e], -1).reshape(-1, 4))
    q = np.concatenate(q)
    normal = og.vertex_normals(flat, og.quad_tris(q))

    # ---- the panels as cut: across from the crease (cm), down from the upper edge; the reference body's for every body (one set of textures)
    down = np.concatenate([[0], np.cumsum(tall[:-1])])
    if layout is None:
        layout = np.zeros((2, ROWS, max(MB, MF) + 1, 2))
        for panel, (n, width) in enumerate(((MB, wide[:, :2]), (MF, wide[:, 2:]))):
            k = np.arange(n + 1)[None] - n // 2
            layout[panel, :, :n + 1, 0] = np.where(k < 0, k * width[:, :1], k * width[:, 1:])
            layout[panel, :, :n + 1, 1] = down[:, None]
    reach_x = np.array([[layout[p, :, :n + 1, 0].min(), layout[p, :, :n + 1, 0].max()] for p, n in ((0, MB), (1, MF))])
    margin = 3.0
    # (left back, left front, right front, right back; a right panel is its left one turned over)
    order, turned = (0, 1, 1, 0), (1.0, 1.0, -1.0, -1.0)
    cells = [float(reach_x[p, 1] - reach_x[p, 0]) for p in order]
    size = max(sum(cells) + 5 * margin, layout[..., 1].max() + 2 * margin)
    start = margin + np.concatenate([[0], np.cumsum(np.array(cells[:-1]) + margin)])
    origin = [start[k] - (reach_x[p, 0] if turned[k] > 0 else -reach_x[p, 1]) for k, p in enumerate(order)]
    pos_out, nor_out, uv_out, src, pat = [], [], [], [], []

    def add(p, n, t, s, info):
        pos_out.append(p); nor_out.append(n); uv_out.append(t); src.append(s); pat.append(info)
        return len(pos_out) - 1
    vid = {}
    for side in range(2):
        for panel, (c0, n) in enumerate(((0, MB), (MB, MF))):
            cell = (0, 1)[panel] if side == 0 else (3, 2)[panel]
            grid = np.zeros((ROWS, n + 1), np.int64)
            for r in range(ROWS):
                for k in range(n + 1):
                    u, v = layout[panel, r, k]
                    u = turned[cell] * u + origin[cell]
                    w = weld[side, r, c0 + k]
                    grid[r, k] = add(flat[w], normal[w], (u / size, (v + margin) / size), w, (side, panel, layout[panel, r, k, 0], layout[panel, r, k, 1], down[-1] - down[r]))
            vid[side, panel] = grid
    faces, edge_vertex = [], {}
    for side in range(2):
        for panel, (c0, n) in enumerate(((0, MB), (MB, MF))):
            g, w = vid[side, panel], weld[side][:, c0:c0 + n + 1]
            for r in range(ROWS - 1):
                for k in range(n):
                    cs = [g[r, k], g[r, k + 1], g[r + 1, k + 1], g[r + 1, k]]
                    ws = [w[r, k], w[r, k + 1], w[r + 1, k + 1], w[r + 1, k]]
                    if side == 1:
                        cs, ws = [cs[1], cs[0], cs[3], cs[2]], [ws[1], ws[0], ws[3], ws[2]]
                    faces += [(cs[0], cs[1], cs[2]), (cs[0], cs[2], cs[3])]
                    for i in range(4):
                        edge_vertex[(ws[i], ws[(i + 1) % 4])] = (cs[i], cs[(i + 1) % 4])
    outer = len(pos_out)

    # ---- the edges (the waist's and the two hems'): over the edge, 2.2 mm thick, and an inside facing (the hem's turned up 3 cm)
    edge = {}
    for a, b, e, d in q:
        for x, y in ((a, b), (b, e), (e, d), (d, a)):
            if x != y:
                edge[(x, y)] = edge.get((x, y), 0) + 1
    border = [(x, y) for (x, y) in edge if (y, x) not in edge]
    into = np.zeros_like(flat)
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
    rim = {}
    for x in after:
        t = flat[after[x]] - flat[before.get(x, x)]
        t /= max(np.linalg.norm(t), 1e-9)
        w = into[x] - t * np.dot(into[x], t)
        w -= normal[x] * np.dot(w, normal[x])
        w /= max(np.linalg.norm(w), 1e-9)
        base, n = np.array(uv_out[first_of[x]]), normal[x]
        facing = 3.0 * scale if row_of[x] == ROWS - 1 else 1.6
        info = pat[first_of[x]]
        rim[x] = [add(flat[x] - w * 0.10 - n * 0.5 * thick, -w, tuple(base), x, info),
                  add(flat[x] - n * thick, -n, tuple(base), x, info),
                  add(flat[x] + w * facing - n * thick, -n, tuple(base + np.array([0.0, 0.004])), x, info)]
    for x, y in border:
        ox, oy = edge_vertex[(x, y)]
        up, vp = [ox] + rim[x], [oy] + rim[y]
        for i in range(3):
            faces += [(vp[i], up[i], up[i + 1]), (vp[i], up[i + 1], vp[i + 1])]
    V, F, src = np.array(pos_out), np.array(faces), np.array(src)

    # ---- what hangs: from the hips down. How far a point may swing: more the further down, less on the inner side, nothing round the crotch point
    free_from = FREE
    row_down = down - down[free_from]
    # (it begins slowly, over 26 cm: over 12 the leg's cloth, pushed up by a bent knee, stood in a ledge of ruffles under the held seat)
    fall = np.clip((row_down - 10.0 * scale) / (row_down[-1] - 10.0 * scale), 0.0, 1.0)
    reach = (cut.swing_thigh + (cut.swing - cut.swing_thigh) * fall) * smooth(row_down / (26.0 * scale))
    inner = 1.0 - smooth(np.minimum(np.arange(M + 1), M - np.arange(M + 1)) / (0.25 * M))
    share_of_row = smooth((row_down + 1.0) / (0.5 * cut.free_over) * 1.6)
    # (how far along the cloth a point is from the crotch curve under the hips. There it has weights of its own too: the body's go from one thigh to the other within a
    # finger's breadth, and the cloth between was drawn out to seven times its length in a stride)
    e = np.concatenate([q[:, [0, 1]], q[:, [1, 2]], q[:, [2, 3]], q[:, [3, 0]]])
    e = e[e[:, 0] != e[:, 1]]
    paths = coo_matrix((np.linalg.norm(flat[e[:, 0]] - flat[e[:, 1]], axis=1) + 1e-3, (e[:, 0], e[:, 1])), shape=(len(flat), len(flat))).tocsr()
    curve = np.unique(weld[0][ROWS_YOKE - 2:RC + 1, (0, M)])
    crotch_cm = dijkstra(paths, directed=False, indices=curve, min_only=True, limit=40.0)
    share_at = np.maximum(share_of_row[row_of], 1.0 - smooth((crotch_cm - 6.0 * scale) / (7.0 * scale)))

    # ---- the simulation mesh: every fourth column, rows about 4 cm apart, from a little over where the cloth is free; the crotch point's row is one of them
    limit = np.zeros((2, ROWS, M + 1))
    for side in range(2):
        limit[side] = reach[:, None] * (1.0 - 0.3 * inner[None]) * smooth((crotch_cm[weld[side]] - 7.0 * scale) / (11.0 * scale))
    limit = np.where(limit < 0.4, 0.0, limit)
    sim_rows = SIM_ROWS
    cols = np.arange(0, M + 1, SIM_STEP)
    particle = {}
    S, max_distance, sim_share, sim_place = [], [], [], []
    grid = np.zeros((2, len(sim_rows), len(cols)), np.int64)
    for side in range(2):
        for i, r in enumerate(sim_rows):
            for j, c in enumerate(cols):
                w = int(weld[side, r, c])
                if w not in particle:
                    particle[w] = len(S)
                    S.append(flat[w]); max_distance.append(limit[side, r, c]); sim_share.append(share_at[w]); sim_place.append((side, r, c))
                grid[side, i, j] = particle[w]
    # (where each drawn vertex is on that grid; an edge's are where the vertex they go round is. Above it they are held: the triangle nearest to them, as the engine has it)
    at_row = np.interp(np.arange(ROWS), sim_rows, np.arange(len(sim_rows)), left=-1.0)
    places = np.concatenate([np.stack(np.broadcast_arrays(side, at_row[:, None], (c0 + np.arange(n + 1))[None] / SIM_STEP), -1).reshape(-1, 3)
                             for side in range(2) for c0, n in ((0, MB), (MB, MF))])
    places = np.concatenate([places, places[[first_of[s] for s in src[outer:]]]])
    ride, ride_weight = smooth_near(np.array(S), grid, places)
    ride_weight[places[:, 1] < 0] = -1.0
    st = []
    for side in range(2):
        g = grid[side]
        for i in range(len(sim_rows) - 1):
            for j in range(len(cols) - 1):
                a, b, e, d = g[i, j], g[i, j + 1], g[i + 1, j + 1], g[i + 1, j]
                if side == 1:
                    a, b, e, d = b, a, d, e
                # (the diagonals alternate: the cloth has no grain that way)
                for t in ([(a, b, e), (a, e, d)] if (i + j) % 2 == 0 else [(a, b, d), (b, e, d)]):
                    if len(set(t)) == 3:
                        st.append(t)
    # (from one point to the next the room grows by at most 3 mm a centimetre, so that no free point hangs at the edge of the held ones: that was the knot at the fork)
    max_distance = np.array(max_distance)
    e = np.array(st)
    e = np.concatenate([e[:, [0, 1]], e[:, [1, 2]], e[:, [2, 0]]])
    e = np.concatenate([e, e[:, ::-1]])
    more = 0.3 * np.linalg.norm(np.array(S)[e[:, 0]] - np.array(S)[e[:, 1]], axis=1)
    for _ in range(len(sim_rows)):
        np.minimum.at(max_distance, e[:, 0], max_distance[e[:, 1]] + more)
    max_distance = np.where(max_distance < 0.3, 0.0, max_distance)

    # ---- skin weights of the hanging part: the body's under each point (its helper joints' given to the joint they hang from), smoothed over the cloth; from the
    # crotch down a leg's cloth goes with that leg, the thigh over the knee and the lower leg under it
    joint = np.array([joint_of(n) for n in skin.names])
    body_w = np.zeros((len(pos), len(BONES)))
    np.add.at(body_w, (np.arange(len(pos))[:, None], joint[skin.bones]), skin.weights)
    not_arm = np.where(skin.arm < 0.3)[0]
    _, near = cKDTree(pos[not_arm]).query(flat, k=3)
    under = body_w[not_arm[near]].mean(1)
    own = weights_of(flat, q, weld, row_of, col_of, side_of, under, crotch_cm, cut, marks)
    share = share_at[src]
    sw = own[[int(weld[s, r, c]) for s, r, c in sim_place]]

    # ---- the skin under it: 0 culled, a value between drawn in, 1 whole. Culled under the fitted part and under the legs' cloth to the calf's middle (no thigh, no
    # knee and not the calf's fullest part can come through: from 7 cm under the knee on, a man's did in the Run); the lower leg, which a swinging hem shows, drawn in a little, and whole from a hand's breadth over the hem down
    value = np.ones(len(pos))
    tree = cKDTree(flat)
    d, near = tree.query(pos)
    n_body = og.vertex_normals(pos, tris)
    before_skin = np.einsum("ij,ij->i", flat[near] - pos, n_body)
    front = before_skin > -0.3
    trunk = skin.arm < 0.35
    at_edge = np.zeros(len(flat), bool)
    at_edge[[x for x in after if row_of[x] == 0]] = True
    to_edge, _ = cKDTree(flat[at_edge]).query(pos)
    hem_z = float(P[:, -1, :, 2].mean())
    covered = trunk & front & (pos[:, 2] < float(P[:, 0, :, 2].max()) + 1.0) & (pos[:, 2] > hem_z)
    fitted = covered & (row_of[near] <= RC + 4) & (d < 4.5)
    value = np.where(fitted, 1.0 - smooth((to_edge - 1.2) / 1.8), value)
    legs = covered & ~fitted & ((skin.leg["l"] + skin.leg["r"]) > 0.5)
    cull_to = marks["knee"] - 15.0 * scale
    drawn = np.minimum(1.0 - 0.72 * smooth((pos[:, 2] - hem_z - 3.0) / 10.0), smooth((cull_to - pos[:, 2]) / (9.0 * scale)) * 0.28)
    drawn = np.where(pos[:, 2] > cull_to, 0.0, np.maximum(drawn, np.where(pos[:, 2] < hem_z + 3.0, 1.0, 0.28 * smooth((cull_to - pos[:, 2]) / (9.0 * scale)))))
    value = np.where(legs, np.minimum(value, drawn), value)
    # (thighs that touch and a heavy belly's fold press the cloth into the skin: what stands out of it there, well under the waistband, is not drawn)
    pressed = trunk & ~front & (d < 6.0) & (pos[:, 2] > marks["knee"]) & (pos[:, 2] < cut.top - 5.0 * scale)
    value = np.where(pressed, 0.0, value)
    value = np.where(value < 0.05, 0.0, value)
    _, one = np.unique(np.round(pos * 100).astype(np.int64), axis=0, return_inverse=True)
    most = np.zeros(one.max() + 1)
    np.maximum.at(most, one.ravel(), value)
    value = most[one.ravel()]

    return dict(garment=NAME, V=V, N=np.array(nor_out), T=np.array(uv_out), F=F, share=share, names=BONES, W=own[src], S=np.array(S), ST=np.array(st), limit=np.array(max_distance),
                sim_share=np.array(sim_share), SW=sw, skin=value, uv_cm=size, layout=layout, pat=np.array(pat, np.float64), outer=outer, sim_rows=np.array(sim_rows), down=down, ride=ride, ride_weight=ride_weight)


def top_rings(fields, marks, cut, cy):
    a = 2.0 * np.pi * np.arange(96) / 96
    zs = np.arange(marks["armpit"] + 13.0 * cut.scale, cut.top - 7.0, -1.0)
    rings = np.array([fields.ring(z, cy, 1.3, angles=a) for z in zs])
    rings = ndimage.gaussian_filter(rings, (1.5, 2.0), mode=("nearest", "wrap"))
    return np.stack([rings * np.cos(a), cy + rings * np.sin(a), np.repeat(zs[:, None], 96, 1)], 2)


def make(job):
    """One body type's trousers: written, and what they measure"""
    kind, layout, weights, out, npz, saved, steps, again = job
    og.SAVED = saved
    skin = og.Skin(weights)
    landmarks = og.Landmarks(skin)
    base = landmarks.of(og.load_body(og.REFERENCE)[0])
    pos, tris = og.load_body(kind)
    head = og.load_body(kind, "face")
    marks = landmarks.of(pos)
    scale = (marks["armpit"] - marks["knee"]) / (base["armpit"] - base["knee"])
    cut = Cut(marks, scale, float(pos[landmarks.crotch, 1].mean()), stance(pos, tris, skin, marks, scale))
    # (the body with its legs upright: every point as far inward as its height's share of the stance. The right leg goes the wrong way: it is behind the wall)
    upright = pos.copy()
    upright[:, 0] -= cut.shear(pos[:, 2])
    made = np.load(os.path.join(out, "%s_%s.npz" % (NAME, kind))) if again else None
    if again:
        P, wide, tall, gaps = (made[k] for k in ("P", "wide", "tall", "gaps"))
    else:
        fields = og.Fields(upright, tris, skin, marks, -3.0, head)
        P, wide, tall, gaps, cy = build(fields, cut, marks, (upright, tris, skin), steps)
    m = finish(P, wide, tall, cut, (pos, tris, skin, marks), layout)
    og.write(os.path.join(out, "%s_%s.mwhg" % (NAME, kind)), m)
    lower = skin.share(lambda n: n.startswith(("lowerarm", "hand", "wrist", "index_", "middle_", "ring_", "pinky_", "thumb_")))
    neck = skin.share(lambda n: n.startswith(("neck", "head")))
    if npz:
        # (for the preview's dummy, which is never drawn undressed: a plain top as rings round the trunk's hull, its sleeves, and the skin the clothes leave bare)
        if again:
            rings = made["top_rings"]
        else:
            rings = top_rings(fields, marks, cut, cy)
        np.savez(os.path.join(out, "%s_%s.npz" % (NAME, kind)), P=P, body=pos, body_tris=tris, head=head[0], head_tris=head[1], gaps=gaps, wide=wide, tall=tall, z=cut.z,
                 top_rings=rings, sleeve=(skin.arm > 0.4) & (lower < 0.5), bare=(lower > 0.4) | (neck > 0.35) | (pos[:, 2] < cut.hem + 6.0),
                 **{k: v for k, v in m.items() if isinstance(v, np.ndarray) or k in ("uv_cm", "outer")})
    legs = P[:, RC + 2:, :M]
    ring = np.linalg.norm(np.roll(legs, -1, 2) - legs, axis=3)
    cloth = np.repeat(wide[RC + 2:], np.diff(PARTS), 1)[None]
    stretch = ring / cloth
    upright_x = np.abs(P[..., 0]) - cut.shear(P[..., 2])
    report = dict(
        vertices=len(m["V"]), triangles=len(m["F"]), particles=len(m["S"]), free=int((m["limit"] >= 0.5).sum()), hem_cm=[round(float(ring[s, -1].sum()), 1) for s in range(2)],
        long=[round(float(np.percentile(np.linalg.norm(np.diff(P[:, RC + 2:, :M], axis=1), axis=3) / tall[None, RC + 2:-1, :M], q)), 3) for q in (1, 50, 99)],
        thigh_cm=round(float(ring[0, 0].sum()), 1), z=[round(float(m["V"][:, 2].max()), 1), round(float(m["V"][:, 2].min()), 1)],
        least_gap_cm=round(float(gaps.min()), 2), gap_legs_cm=[round(float(np.percentile(gaps[:, RC + 4:], q)), 2) for q in (0, 1, 50)],
        stretch=[round(float(np.percentile(stretch, q)), 2) for q in (1, 50, 99)], to_middle_cm=round(float(upright_x[:, RC + 1:].min()), 2),
        skin_culled=int((m["skin"] <= 0.1).sum()), skin_drawn_in=int(((m["skin"] > 0.1) & (m["skin"] < 0.9)).sum()), lean=round(cut.lean, 4),
        marks={k: round(v, 1) for k, v in marks.items()}, cut=dict(top=round(cut.top, 1), point=round(cut.point, 1), hem=round(cut.hem, 1)))
    return kind, report, m["layout"]


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--weights", required=True)
    p.add_argument("--out", required=True)
    p.add_argument("--saved", default=og.SAVED, help="the project's Saved folder (MwhP2/bt_<type>_body_*.bin)")
    p.add_argument("--types", default=",".join(og.TYPES))
    p.add_argument("--npz", action="store_true", help="the arrays too, for palazzo_view.py and palazzo_textures.py")
    p.add_argument("--steps", type=int, default=400, help="how long the cloth settles (0: as drawn)")
    p.add_argument("--finish", action="store_true", help="only what comes after the drape, from the arrays an earlier run wrote (--npz)")
    p.add_argument("--jobs", type=int, default=6)
    a = p.parse_args()
    os.makedirs(a.out, exist_ok=True)
    # (the reference body first: its pattern layout is every body's, for one set of textures)
    _, first, layout = make((og.REFERENCE, None, a.weights, a.out, a.npz, a.saved, a.steps, a.finish))
    report = {og.REFERENCE: first}
    others = [(kind, layout, a.weights, a.out, a.npz, a.saved, a.steps, a.finish) for kind in a.types.split(",") if kind != og.REFERENCE]
    if others:
        with multiprocessing.Pool(max(min(a.jobs, len(others)), 1)) as pool:
            for kind, more, _ in pool.imap(make, others):
                report[kind] = more
                print(kind, flush=True)
    json.dump(report, open(os.path.join(a.out, "report_%s.json" % NAME), "w"), indent=1)
    for kind, r in report.items():
        print(kind, "hem", r["hem_cm"], "thigh", r["thigh_cm"], "z", r["z"], "gap", r["least_gap_cm"], r["gap_legs_cm"], "stretch", r["stretch"], r["long"], "middle", r["to_middle_cm"],
              "particles", r["particles"], r["free"], "vertices", r["vertices"], "skin", r["skin_culled"], r["skin_drawn_in"])


if __name__ == "__main__":
    main()
