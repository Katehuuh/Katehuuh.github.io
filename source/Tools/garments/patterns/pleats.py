"""A short pleated skirt of our own design (Docs/CYCLE7A.md, "Wardrobe"): 32 knife pleats, all turned one way, stitched down over the hips and free below, a flat
waistband with a buttoned overlap, and shorts sewn in under it. For each of the 18 fixed body types:

  1. the pattern: a straight strip of cloth, twice as long as the hips are wide. A pleat takes a period L of it: from its knife edge K back under itself for a
     quarter to the inner fold I, and forward again over three quarters to the next knife edge. The knife edges run with the grain; toward the waist a pleat only lies deeper
  2. draped: over the hips the faces lie on the body in small steps; from the release line down the ring of the knife edges falls over the body under gravity, its
     pressed creases as weak springs along it; each inner fold then lies where two neighbouring knife edges put it (fold_places)
  3. finished: panels with rounded creases, a turned hem, the waistband as a piece of its own, the shorts from the body's own surface, bridged and hemmed; a texture layout in
     which eight pleats fill the picture's width; skin weights; the simulation mesh: the knife edges alone are simulated, a smooth ring that widens and narrows, and the
     game folds the pleats between them (MwhOutfitFit::FoldPleats, the same rule as fold_places); the skin under it

  python pleats.py --weights <prefix of an mwh.outfitdump> --out <folder> [--saved <the project's Saved>] [--types f_med_nrw,...] [--npz] [--jobs 8] [--textures <folder>]

Writes PleatedSkirt_<type>.mwhg (own_garments.write), with the chunks
  NTRI  the simulation triangles that give the cloth its normals: all, every panel has particles of its own
  VTRI  per vertex the simulation triangle of its own panel
  FOLD  how a pleat folds between two knife edges, and per row and pleat its particles
  RING  the triangles that are simulated: over the knife edges alone
  SECT  the first render triangle of the second section: what is not cloth (the shorts)
"""
import argparse
import json
import multiprocessing
import os
import sys

import numpy as np
from scipy import ndimage
from scipy.spatial import cKDTree

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
import own_garments as og  # noqa: E402

NAME = "PleatedSkirt"
PLEATS = 32
PER_PICTURE = 8         # pleats across the texture
SHEET = 48.0            # the texture's side on the reference body (cm), up the cloth
PERIOD = 5.49           # a pleat's cloth on the reference body (cm): eight of them are the texture's width (43.9 cm)
RELEASE = 29.7          # the release line over the hem in the texture (cm)
HEM_AT = 40.4           # the hem's edge in it (cm from its top)
BAND_AT = 41.6          # the waistband's upper edge in it
SEWN, FREE = 11, 23     # rows of the faces over the hips, rows of the free part (the release line is its first)
EASE = 0.62             # the cloth's lowest layer off the skin (cm), over the hips
LOOSE = 0.98            # and from the release line down, over the shorts (the game keeps those 0.55 cm off the skin)
FAN = 0.24              # how much wider than shut the pleats hang at the hem, at rest
STEP = 0.50             # how far a knife edge stands over it where the pleats are closed
OPEN = 0.75             # and at most where they open: pressed against the body, a fold lies flat rather than going into it
OPEN_HEM = 1.20         # at the hem, where there is room: every pleat a step there (own_garments.json: OpenHemCm is the same for the game)
SHUT_TOP = 0.70         # and how much of STEP the folds have where they come out from under the sewn part (json: ShutTop)
SEWN_DEEP = 0.165       # how far a face over the hips goes in from its knife edge to under the pleat before (cm): pressed flat and sewn down, a top's hem lies smooth on it
FACE_OVER_UNDER = 3.0   # a face's width by the folded-under panel's
CLOTH = 0.14            # the cloth's thickness
SHORTS_OFF = 0.12       # the shorts off the skin (cm)
SHORTS_IN = 0.50        # and in it, from 3 cm over their legs' hems up: the skin is not drawn there, and the cloth has more room
SHORTS_MARK = 1.0 / 255.0   # their share of own skin weights: next to none, and the game's mark for a piece that lies on the skin itself (MwhOutfitFit::UnderPieceMark)
RAMP = 0.012            # how far the cloth may go from its skinned place: this times the 2.5th power of the way down from the release line (cm)
BAND = 3.4
BAND_COLUMNS = 128
FACE = (0.045, 0.34, 0.67, 0.955)       # a face's columns between its inner fold (0) and its knife edge (1): beside the creases, and two in the middle
UNDER = 0.12                             # the folded-under panel's column, from the knife edge


def smooth(x):
    return og.smooth(x)


class Ring:
    """A closed curve round the body at a height, by the share of its length (from the left side seam forward): places, outward normals"""

    def __init__(self, radii, centre, z):
        a = 2.0 * np.pi * np.arange(og.N) / og.N
        p = np.stack([radii * np.cos(a), centre + radii * np.sin(a)], 1)
        q = np.concatenate([p, p[:1]])
        d = np.concatenate([[0], np.cumsum(np.linalg.norm(np.diff(q, axis=0), axis=1))])
        self.length, self.z = d[-1], z
        self.s = d / d[-1]
        self.p = q
        t = np.roll(p, -1, 0) - np.roll(p, 1, 0)
        n = np.stack([t[:, 1], -t[:, 0]], 1)
        n /= np.linalg.norm(n, axis=1, keepdims=True)
        self.n = np.concatenate([n, n[:1]])

    def at(self, s, off=0.0, z=None):
        s = np.mod(np.asarray(s, float), 1.0)
        p = np.stack([np.interp(s, self.s, self.p[:, k]) for k in range(2)], -1)
        n = np.stack([np.interp(s, self.s, self.n[:, k]) for k in range(2)], -1)
        n /= np.linalg.norm(n, axis=-1, keepdims=True)
        xy = p + n * np.asarray(off, float)[..., None] if np.ndim(off) else p + n * off
        return np.concatenate([xy, np.broadcast_to(self.z if z is None else z, xy.shape[:-1])[..., None]], -1)


def drape(fields, marks, scale):
    """The skirt's surface: per row the knife edges and the inner folds, and the rings the faces over the hips lie on"""
    band = BAND * scale
    z_top = marks["waist"] + 0.4 * band
    z_band = z_top - band
    z_release = marks["waist"] - 12.0 * scale
    z_hem = marks["crotch"] - 0.48 * (marks["crotch"] - marks["knee"])
    middle = [fields.ring(z, 3.0, 0.0) for z in (marks["hip"], marks["waist"])]
    centre = 3.0 + 0.5 * float(np.mean([r[45] - r[135] for r in middle]))
    zs = np.concatenate([np.linspace(z_top + 0.2, z_band + 0.9, 5)[:-1], np.linspace(z_band + 0.9, z_release, SEWN + 1)])
    ease = EASE + (LOOSE - EASE) * smooth((z_band - 1.5 * scale - zs) / (6.0 * scale))
    raw = np.array([fields.ring(z, centre, e) for z, e in zip(zs, ease)])
    # (the distance fields are rounder than the skin: a ring keeps off the skin itself too)
    a = 2.0 * np.pi * np.arange(og.N) / og.N
    for r, z in enumerate(zs):
        p = np.stack([raw[r] * np.cos(a), centre + raw[r] * np.sin(a), np.full(og.N, z)], 1)
        q = fields.off_skin(p, ease[r] - 0.02)
        raw[r] = np.maximum(raw[r], np.hypot(q[:, 0], q[:, 1] - centre))
    radii = raw.copy()
    # (hung, not wrapped, and the body's small bumps ironed out)
    for r in range(5, len(radii)):
        radii[r] = np.maximum(radii[r], radii[r - 1] - 0.05)
    # (ironed, and nowhere nearer than it was)
    for turn in range(3):
        radii = ndimage.gaussian_filter(np.maximum(radii, raw), (1.2, 2.5), mode=("nearest", "wrap"))
    rings = [Ring(radii[r], centre, zs[r]) for r in range(len(zs))]
    upper, sewn, release = rings[:5], rings[4:-1], rings[-1]
    k = np.arange(PLEATS)
    p = (release.length + 2.0 * np.pi * STEP) / PLEATS
    d = 0.5 * p
    length = (z_release - z_hem) * 1.02
    down = np.linspace(0.0, length, FREE)

    # the free part: the knife edges alone, a ring that leans out a little; the inner folds go where they put them
    lean = np.tan(np.radians(5.0))
    K = np.zeros((FREE, PLEATS, 3))
    K[0] = release.at(k / PLEATS, STEP)
    for r in range(1, FREE):
        z = z_release - down[r] / np.hypot(1.0, lean)
        body = fields.ring(z, centre, LOOSE + OPEN)
        K[r] = Ring(ndimage.gaussian_filter1d(np.maximum(radii[-1] + STEP + lean * (z_release - z), body), 3.0, mode="wrap"), centre, z).at(k / PLEATS)
    above = np.array([ring.at(k / PLEATS, STEP) for ring in sewn[-3:]])
    points = np.concatenate([K.reshape(-1, 3), above.reshape(-1, 3)])
    ids = np.arange(FREE * PLEATS).reshape(FREE, -1)
    top = ids.max() + 1 + np.arange(3 * PLEATS).reshape(3, -1)
    held = np.zeros(len(points), bool)
    held[ids[0]] = held[top] = True
    A, B, R, S = [], [], [], []

    def link(a, b, rest, stiff):
        a, b = np.broadcast_arrays(a, b)
        A.append(a.ravel()); B.append(b.ravel()); R.append(np.broadcast_to(rest, a.shape).ravel()); S.append(np.broadcast_to(stiff, a.shape).ravel())
    tall = down[1] - down[0]
    link(ids[:-1], ids[1:], tall, 1.0)
    for step, stiff in ((2, 0.15), (4, 0.20), (8, 0.20)):
        link(ids[:-step], ids[step:], 0.995 * step * tall, -stiff)
    # (the knife edges go on in the direction they have in the sewn part)
    edges = np.concatenate([top, ids])
    height = np.concatenate([[np.linalg.norm(above[j + 1] - above[j], axis=1).mean() for j in range(2)], [np.linalg.norm(K[0] - above[2], axis=1).mean()], np.full(FREE - 1, tall)])
    at = np.concatenate([[0], np.cumsum(height)])
    for step, stiff in ((2, 0.10), (4, 0.10)):
        for r in range(max(0, 3 - step), 3):
            link(edges[r], edges[r + step], 0.99 * (at[r + step] - at[r]), -stiff)
    # (the pressed creases: a pleat wants to stay nearly shut, a little less toward the hem, no two quite the same)
    rng = np.random.default_rng(19)
    uneven = ndimage.gaussian_filter1d(rng.standard_normal(PLEATS), 0.7, mode="wrap")
    uneven = 1.0 + 0.35 * uneven / np.abs(uneven).max()
    open_to = p * (1.0 + FAN * smooth(down / length * 0.9)[:, None] * uneven[None])
    link(ids[1:], np.roll(ids[1:], -1, 1), open_to[1:], 0.12)
    link(ids[:-1], np.roll(ids[1:], -1, 1), np.hypot(tall, open_to[1:]), 0.06)
    link(np.roll(ids[:-1], -1, 1), ids[1:], np.hypot(tall, open_to[1:]), 0.06)
    # (and the pleated cloth is stiff along the ring: it does not buckle between its pleats)
    for step, stiff in ((2, 0.25), (3, 0.25), (5, 0.20), (8, 0.10)):
        link(ids[1:], np.roll(ids[1:], -step, 1), sum(np.roll(open_to, -j, 1) for j in range(step))[1:] * (0.99 - 0.010 * step), -stiff)
    links = [np.concatenate(x) for x in (A, B, R, S)]
    out = og.drape(points, held, links, fields.hull, LOOSE + 0.5 * (STEP + OPEN), steps=900, iters=16)[:FREE * PLEATS].reshape(FREE, PLEATS, 3)
    # (the edges straight from row to row: the solver's rest taken out)
    for turn in range(3):
        out[1:-1] = 0.5 * out[1:-1] + 0.25 * (out[:-2] + out[2:])
    K = out
    I = fold_places(K)
    # (the cut lies nearer the skin than the game's cloth, which keeps its folds' depth off it: here a deep fold stops short of the leg)
    for turn in range(3):
        I = I + outward_of(K) * np.clip(0.45 - fields.solid(I.reshape(-1, 3)).reshape(I.shape[:2]), 0.0, 0.6)[..., None]
    turned = [int((inside_out(K, I)[1:] > 0.02).sum())]
    cut = dict(K=K, I=I, turned=turned, upper=upper, sewn=sewn, release=release, p=p, d=d, down=down, z_top=z_top, z_band=z_band, z_release=z_release, z_hem=z_hem,
               centre=centre, scale=scale, band=band)
    return cut


def fold_places(K):
    """Where the inner fold between each knife edge K_k and the next lies (rows x pleats): the folded-under panel goes back from K_k, the face forward from its end to K_k+1, a
    triangle of their two widths over the edges' distance. Shut, the fold lies under the pleat before; wide open, the cloth is flat. The folded-under panel is half as wide as
    the pleats stand apart in the first row, where they are shut. (MwhOutfitFit::FoldPleats is the same rule.)"""
    along = np.roll(K, -1, 1) - K
    w = np.maximum(np.linalg.norm(along, axis=-1, keepdims=True), 1e-6)
    after = along / w                                   # (from each edge to the next, and from the one before to it)
    before = np.roll(after, 1, 1)
    down = np.concatenate([K[1:2] - K[:1], K[2:] - K[:-2], K[-1:] - K[-2:-1]])
    n = np.cross(down, np.roll(K, -1, 1) - np.roll(K, 1, 1))
    n /= np.maximum(np.linalg.norm(n, axis=-1, keepdims=True), 1e-9)
    under = 0.5 * float(w[0].mean())
    # (back by the panel's width at most, and where the pleats are pushed together by most of the pleat before)
    x = np.clip((w * w - (FACE_OVER_UNDER ** 2 - 1.0) * under * under) / (2.0 * w), np.maximum(-under, -0.7 * np.roll(w, 1, 1)), w / (1.0 + FACE_OVER_UNDER))
    way = np.arange(len(K))[:, None, None] / (len(K) - 1.0)
    shut = STEP * (SHUT_TOP + (1.0 - SHUT_TOP) * smooth(way / 0.3))
    y = np.clip(np.sqrt(np.maximum(under * under - x * x, 0.0)), shut, np.maximum(shut, OPEN + (OPEN_HEM - OPEN) * way))
    # (under the pleat before: along it, or on along its own where the ring turns inward, whichever lies deeper; and deeper than that pleat's own face, which leans in where the ring turns)
    dot = lambda a, b: (a * b).sum(-1, keepdims=True)
    back = np.where(dot(before, n) > dot(after, n), before, after)
    turn = np.maximum(-2.0 * dot(after, n), 0.0)
    y = np.where(x < 0.0, np.maximum(y, 0.7 * shut - 0.5 * x * np.roll(turn, 1, 1)), y)
    return K + x * np.where(x < 0.0, back, after) - y * n


def outward_of(K):
    """The horizontal direction out of the skirt at each knife edge"""
    along = np.roll(K, -1, 1) - np.roll(K, 1, 1)
    n = np.stack([along[..., 1], -along[..., 0], np.zeros(K.shape[:2])], -1)
    return n / np.maximum(np.linalg.norm(n, axis=-1, keepdims=True), 1e-9)


def inside_out(K, I):
    """How far each inner fold lies outside the chord of its pleat's two knife edges (cm; where it belongs: below 0). I_k folds back from K_k: the chord is K_k-1 to K_k when shut"""
    before = np.roll(K, 1, 1)
    chord = K - before
    out = np.stack([chord[..., 1], -chord[..., 0]], -1)
    out /= np.maximum(np.linalg.norm(out, axis=-1, keepdims=True), 1e-9)
    return ((I - before)[..., :2] * out).sum(-1)


def layers(K, I):
    """How the folded layers lie over each other: how far each inner fold is under the face over it (from the inner fold before to its own knife edge), and how far each knife
    edge is over the next face (cm, positive where they belong)"""
    def out_of(p, a, b):
        e = b - a
        n = np.stack([e[..., 1], -e[..., 0]], -1)
        n /= np.maximum(np.linalg.norm(n, axis=-1, keepdims=True), 1e-9)
        return ((p - a)[..., :2] * n).sum(-1)
    return -out_of(I, np.roll(I, 1, 1), K), out_of(K, I, np.roll(K, -1, 1))


def folds_turned(cut):
    """The places of the free part where the layers lie wrong: folds turned inside out, layers through each other"""
    under, over = layers(cut["K"], cut["I"])
    return [int((inside_out(cut["K"], cut["I"])[1:] > 0.02).sum()), int((under[1:] < 0.03).sum() + (over[1:] < 0.03).sum())]


# ---------------------------------------------------------------------------------------------------------------------
# The mesh

class Mesh:
    """Vertices (place, normal or none yet, texture place, row down the cloth from the release, share of the way round, piece) and faces"""

    def __init__(self):
        self.p, self.t, self.info, self.faces, self.count = [], [], [], [], 0

    def add(self, p, t, down, s, weld=None):
        p = np.asarray(p, float).reshape(-1, 3)
        n = len(p)
        self.p.append(p)
        self.t.append(np.asarray(t, float).reshape(-1, 2))
        self.info.append(np.stack([np.broadcast_to(np.asarray(down, float).ravel() if np.ndim(down) else down, n), np.broadcast_to(np.asarray(s, float).ravel() if np.ndim(s) else s, n)], 1))
        self.count += n
        return np.arange(self.count - n, self.count)

    def quads(self, a, b, e, d):
        """a b over d e, left to right and down as seen from outside"""
        q = np.stack([np.ravel(x) for x in np.broadcast_arrays(a, b, e, d)], 1)
        self.faces.append(og.quad_tris(q))

    def arrays(self):
        return np.concatenate(self.p), np.concatenate(self.t), np.concatenate(self.info), np.concatenate(self.faces)


def welded_normals(p, faces, group=None):
    """Smooth normals over vertices at one place (of one group)"""
    key = np.round(p * 2000).astype(np.int64)
    if group is not None:
        key = np.concatenate([key, np.asarray(group)[:, None]], 1)
    _, one = np.unique(key, axis=0, return_inverse=True)
    one = one.ravel()
    n = np.zeros((one.max() + 1, 3))
    f = np.cross(p[faces[:, 2]] - p[faces[:, 0]], p[faces[:, 1]] - p[faces[:, 0]])
    for k in range(3):
        np.add.at(n, one[faces[:, k]], f)
    return (n / np.maximum(np.linalg.norm(n, axis=1, keepdims=True), 1e-9))[one]


def sheet(u, up):
    """A place in the texture: u in pleats across it, up in cm over the hem's edge (the reference's cm)"""
    return np.stack([np.asarray(u) / PER_PICTURE - 0.5, np.broadcast_to((HEM_AT - np.asarray(up)) / SHEET, np.shape(u))], -1)


def panels(cut, mesh):
    """The pleats, outside, with their turned hem: rows over the hips (faces and the small step under each knife edge), then the free folded strip"""
    K, I, p = cut["K"], cut["I"], cut["p"]
    scale = cut["scale"]
    k = np.arange(PLEATS)
    rows = []                                              # per row [pleat][I, faces.., K of the next, under] places, u (in periods from the pleat's knife edge), cm over the hem, down
    fractions = np.concatenate([[0.0], FACE, [1.0]])
    for ring in cut["sewn"] + [cut["release"]]:
        last = ring is cut["release"]
        z = ring.z + (0.35 * scale if last else 0.0)       # (the last sewn row lies just over the release line)
        spacing = ring.length / PLEATS
        near = smooth((cut["z_band"] - z) / (3.0 * scale))
        step = STEP * (0.62 + 0.38 * near)                  # (pressed flatter where the waistband takes them)
        s = (k[:, None] + fractions[None]) / PLEATS
        off = step - (SEWN_DEEP * (1.0 - fractions))[None]
        P = ring.at(s, off, z)
        wide = np.minimum(0.5 * spacing / (cut["release"].length / PLEATS), 0.74)
        u = 1.0 - wide * (1.0 - fractions)
        under = ring.at((k + 1.0) / PLEATS, step - 0.5 * SEWN_DEEP, z)
        rows.append((np.concatenate([P, under[:, None]], 1), np.concatenate([u, [1.0 + 0.04]]), RELEASE + (z - cut["z_release"]) / scale, z))
    arc = cut["release"].at((k[:, None] - 0.5 + 1.5 * fractions[None]) / PLEATS, STEP * (1.0 - SHUT_TOP * (1.0 - fractions[None])))
    chord = I[0][:, None] + (np.roll(K[0], -1, 0) - I[0])[:, None] * fractions[None, :, None]
    for r in range(FREE):
        after = np.roll(K[r], -1, 0)
        P = I[r][:, None] + (after - I[r])[:, None] * fractions[None, :, None]
        P = P + (arc - chord) * (1.0 - smooth(r / 7.0))
        under = after + (np.roll(I[r], -1, 0) - after) * UNDER
        rows.append((np.concatenate([P, under[:, None]], 1), np.concatenate([0.25 + 0.75 * fractions, [1.0 + 0.25 * UNDER]]), RELEASE * (1.0 - cut["down"][r] / cut["down"][-1]), None))
    columns = len(fractions) + 1                            # I, four of the face, K, the folded-under one
    grid = np.zeros((len(rows), PLEATS, columns), int)
    seam = np.zeros((len(rows), PLEATS), int)               # (an inner fold's second vertex, where the picture begins again)
    first_free = len(rows) - FREE
    for r, (P, u, up, z) in enumerate(rows):
        block = (k % PER_PICTURE)[:, None]
        down = cut["down"][r - first_free] if r >= first_free else -(z - cut["z_release"])
        s = (k[:, None] + np.concatenate([fractions, [1.0]])[None]) / PLEATS
        grid[r] = mesh.add(P, sheet(block + u[None], up), down, s).reshape(PLEATS, columns)
        # (the next pleat's inner fold as this one's folded-under panel ends in it)
        seam[r] = np.roll(grid[r][:, 0], -1)
        ends = np.where(k % PER_PICTURE == PER_PICTURE - 1)[0]
        inner = np.roll(P[:, 0], -1, 0)[ends]
        own = u[0] if r >= first_free else 0.08
        seam[r, ends] = mesh.add(inner, sheet(np.full(len(ends), PER_PICTURE + own), up), down, (ends + 1.0) / PLEATS)
    lines = np.concatenate([grid.reshape(len(rows), PLEATS, columns), seam[:, :, None]], 2)     # I a a a a K b I'
    for c in range(columns):
        a, b = lines[:-1, :, c], lines[:-1, :, c + 1]
        d, e = lines[1:, :, c], lines[1:, :, c + 1]
        mesh.quads(a, b, e, d)
    return lines, first_free


def hem(cut, mesh, lines, normals):
    """The turned hem: over the edge, the cloth's thickness, and inside up to the stitch"""
    P = np.concatenate(mesh.p)
    T = np.concatenate(mesh.t)
    info = np.concatenate(mesh.info)
    high = 1.9 * cut["scale"]
    down = cut["down"]
    edge = lines[-1]
    # (the row of the stitch: between two rows of the panel)
    t = (down[-1] - high - down[0]) / (down[1] - down[0])
    r = int(np.floor(t))
    f = t - r
    first = len(lines) - FREE
    row = lambda i: P[lines[first + i]]
    top = row(r) * (1 - f) + row(r + 1) * f
    n_top = normals[lines[first + r]] * (1 - f) + normals[lines[first + r + 1]] * f
    n = normals[edge]
    # (inside a crease the turned cloth is narrower: the offset goes with the panel's own side)
    thick = CLOTH
    a = mesh.add(P[edge] - n * 0.5 * thick + np.array([0, 0, -0.05]), T[edge] + np.array([0, 0.05 / SHEET]), down[-1], info[edge.ravel(), 1])
    b = mesh.add(P[edge] - n * thick, T[edge] + np.array([0, 0.10 / SHEET]), down[-1], info[edge.ravel(), 1])
    c = mesh.add(top - n_top * thick * 0.9, T[lines[first + r]] * (1 - f) + T[lines[first + r + 1]] * f, down[-1] - high, info[edge.ravel(), 1])
    shape = edge.shape
    chain = [edge, a.reshape(shape), b.reshape(shape), c.reshape(shape)]
    for upper, lower in zip(chain[:-1], chain[1:]):
        mesh.quads(upper[:, :-1], upper[:, 1:], lower[:, 1:], lower[:, :-1])
    return chain[1:]


def waistband(cut, mesh):
    """The band: a flat piece of its own over the pleats' upper ends, closed at the left side by an overlap with a button"""
    z0, z1, scale = cut["z_band"], cut["z_top"], cut["scale"]
    inner, outer = 0.02, 0.36
    fold = 0.07
    profile = [(inner, z0 + 0.7, 5.2), (inner, z0 + fold, 4.1), (inner + 0.05, z0, 3.55), (outer - 0.05, z0, 3.47), (outer, z0 + fold, BAND - 0.07)]
    profile += [(outer, z0 + (z1 - z0) * f, BAND * (1 - f)) for f in (0.25, 0.5, 0.75)]
    profile += [(outer, z1 - fold, 0.07), (outer - 0.05, z1, -0.05), (inner + 0.05, z1, -0.25), (inner, z1 - fold, -0.32), (inner, z1 - 1.6 * scale, -0.8)]
    rings = cut["upper"]
    zs = np.array([r.z for r in rings])[::-1]
    girth = float(np.mean([r.length for r in rings]))
    s0 = 0.035                                              # the overlap's edge: a little before the left side
    s = s0 + np.arange(BAND_COLUMNS + 1) / BAND_COLUMNS
    lap = 3.4 * scale / girth                               # (how far the upper end lies on the lower one)
    lift = 0.17 * (1.0 - smooth((s - s0) / lap - 0.35))
    ids = np.zeros((len(profile), BAND_COLUMNS + 1), int)
    for j, (off, z, v) in enumerate(profile):
        z = float(z)
        f = np.clip(np.interp(z, zs, np.arange(len(zs))), 0, len(zs) - 1.0001)
        lo = int(f)
        a, b = rings[::-1][lo], rings[::-1][lo + 1]
        P = a.at(s, off + lift, z) * (1 - (f - lo)) + b.at(s, off + lift, z) * (f - lo)
        u = (s - s0) * girth / scale
        ids[j] = mesh.add(P, np.stack([u / (PERIOD * PER_PICTURE) - 0.5, np.full(len(s), (BAND_AT + v) / SHEET)], 1), -(z - cut["z_release"]), s)
    # (the profile runs from the inside round the lower edge up the outside: seen from outside each row lies over the one before)
    mesh.quads(ids[1:, :-1], ids[1:, 1:], ids[:-1, 1:], ids[:-1, :-1])
    # the overlap's end
    mesh.quads(ids[1:, -1], ids[1:, 0], ids[:-1, 0], ids[:-1, -1])
    # the button
    z = 0.5 * (z0 + z1)
    middle = s0 + 1.25 * scale / girth
    f = np.interp(z, zs, np.arange(len(zs)))
    ring = rings[::-1][int(round(f))]
    at = ring.at(middle, outer + 0.17, z)
    n = ring.at(middle, 1.0, z) - ring.at(middle, 0.0, z)
    across = np.array([-n[1], n[0], 0.0])
    a = 2.0 * np.pi * np.arange(20) / 20
    radius = 0.72 * scale
    shape = [(1.0, -0.05), (1.0, 0.13), (0.93, 0.20), (0.80, 0.21), (0.70, 0.15), (0.0, 0.14)]
    rim = []
    for share, height in shape:
        P = at + radius * share * (np.cos(a)[:, None] * across + np.sin(a)[:, None] * np.array([0, 0, 1.0])) + n * height
        t = np.stack([0.5 * np.cos(a) * share, 0.5 * np.sin(a) * share], 1) / SHEET + np.array([0.0, 47.3 / SHEET])
        rim.append(mesh.add(P, t, -(z - cut["z_release"]), middle))
    for low, high in zip(rim[:-1], rim[1:]):
        mesh.quads(high, np.roll(high, -1), np.roll(low, -1), low)
    return ids


def shorts_pattern(skin, marks, pos, tris, uv, z_hem, scale, high):
    """The shorts' surface on a body: the skin's triangles from a height down to the thighs, cut off level over the skirt's hem; its points named by the body's edges"""
    low = max(marks["crotch"] - 3.2 * scale, z_hem + 3.5 * scale)
    keep = [tuple(t) for t in tris[(skin.arm[tris] < 0.35).all(1)]]
    names, points = {}, []

    def vertex(a, b, f):
        key = (a, a, 0.0) if f == 0.0 or a == b else (a, b, round(f, 9)) if a < b else (b, a, round(1 - f, 9))
        if key not in names:
            names[key] = len(points)
            points.append(key)
        return names[key]
    z = pos[:, 2]
    out = []
    for t in keep:
        ring = [(a, a, 0.0) for a in t]
        height = lambda v: z[v[0]] * (1 - v[2]) + z[v[1]] * v[2]
        if all(height(v) < low for v in ring) or all(height(v) > high for v in ring):
            continue
        for limit, sign in ((low, 1.0), (high, -1.0)):
            cut = []
            for i in range(len(ring)):
                a, b = ring[i], ring[(i + 1) % len(ring)]
                ha, hb = (height(a) - limit) * sign, (height(b) - limit) * sign
                if ha >= 0:
                    cut.append(a)
                if (ha >= 0) != (hb >= 0) and a[2] == 0.0 and b[2] == 0.0:
                    cut.append((a[0], b[0], ha / (ha - hb)))
            ring = cut
            if len(ring) < 3:
                break
        if len(ring) < 3:
            continue
        ids = [vertex(*v) for v in ring]
        for i in range(1, len(ids) - 1):
            if len({ids[0], ids[i], ids[i + 1]}) == 3:
                out.append((ids[0], ids[i], ids[i + 1]))
    points = np.array([(a, b, f) for a, b, f in points])
    a, b, f = points[:, 0].astype(int), points[:, 1].astype(int), points[:, 2:]
    faces = np.array(out)
    P = pos[a] * (1 - f) + pos[b] * f
    T = uv[a] * (1 - f) + uv[b] * f
    e = faces[:, [0, 1]]
    across = np.linalg.norm(T[e[:, 1]] - T[e[:, 0]], axis=1)
    size = float(np.median(np.linalg.norm(P[e[:, 1]] - P[e[:, 0]], axis=1)[across > 1e-7] / across[across > 1e-7]))
    # (the vertices at one place, a seam of the skin's layout, are one point of the cloth)
    _, one = np.unique(np.round(P * 500).astype(np.int64), axis=0, return_inverse=True)
    one = one.ravel()
    edge = {}
    for t in one[faces]:
        for x, y in ((t[0], t[1]), (t[1], t[2]), (t[2], t[0])):
            edge[(x, y)] = edge.get((x, y), 0) + 1
    border = [(x, y) for x, y in edge if (y, x) not in edge]
    place = np.zeros((one.max() + 1, 3))
    place[one] = P
    legs = [(x, y) for x, y in border if place[x, 2] < low + 1.0 and place[y, 2] < low + 1.0]
    return dict(a=a, b=b, f=f, faces=faces, uv=(T - T.mean(0)) * size / SHEET, one=one, border=np.array(border), legs=np.array(legs))


def shorts(pattern, body, fields, marks):
    """The shorts on a body: close on the skin (further off they came through the skirt over the thighs: up to 1.3 cm on the hips' sides), bridged between the legs, ironed"""
    pos = body[0]
    a, b, f, one = pattern["a"], pattern["b"], pattern["f"], pattern["one"]
    P = np.zeros((one.max() + 1, 3))
    P[one] = pos[a] * (1 - f) + pos[b] * f
    faces = one[pattern["faces"]]
    start = P.copy()
    n = og.vertex_normals(P, faces)
    P += SHORTS_OFF * n
    pairs = np.unique(np.sort(np.concatenate([faces[:, [0, 1]], faces[:, [1, 2]], faces[:, [2, 0]]]), 1), axis=0)
    count = np.zeros(len(P))
    np.add.at(count, pairs.ravel(), 1)
    border = np.zeros(len(P), bool)
    border[pattern["border"].ravel()] = True
    ring = np.unique(np.sort(pattern["border"], 1), axis=0)
    ring_count = np.zeros(len(P))
    np.add.at(ring_count, ring.ravel(), 1)
    over = start[:, 2] > marks["crotch"] + 1.5
    between = over * (1.0 - smooth((np.abs(start[:, 0]) - 2.0) / 3.0))
    h = 0.4
    for turn in range(30):
        mean = np.zeros_like(P)
        np.add.at(mean, pairs[:, 0], P[pairs[:, 1]])
        np.add.at(mean, pairs[:, 1], P[pairs[:, 0]])
        mean /= np.maximum(count, 1)[:, None]
        along = np.zeros_like(P)
        np.add.at(along, ring[:, 0], P[ring[:, 1]])
        np.add.at(along, ring[:, 1], P[ring[:, 0]])
        along /= np.maximum(ring_count, 1)[:, None]
        P = np.where(border[:, None], 0.6 * P + 0.4 * along, 0.5 * P + 0.5 * mean)
        # (the cloth is drawn over the hollows: out to the trunk's hull)
        v = fields.hull(P)
        g = np.stack([fields.hull(P + h * e) - fields.hull(P - h * e) for e in np.eye(3)], 1)
        g[:, 2] = 0.0
        g /= np.maximum(np.linalg.norm(g, axis=1, keepdims=True), 1e-6)
        P += (between * np.where(v < 0.30, 0.30 - v, 0.0))[:, None] * g * 0.7
        P = fields.off_skin(P, SHORTS_OFF)
        # (where the thighs touch, off the one is into the other: a leg's cloth stays by its own skin)
        go = P - start
        far = np.linalg.norm(go, axis=1)
        most = np.where(over, SHORTS_OFF + 0.2 + 3.0 * between, SHORTS_OFF + 0.2)
        P = np.where((far > most)[:, None], start + go * (most / np.maximum(far, 1e-6))[:, None], P)
    return P, faces


def under_cloth(cut, P, least=0.16):
    """The shorts' points kept under the skirt: how far each lies outside the folded strip's section at its height, less least; they go in by it, not into the skin by more than its cull hides"""
    K, I = cut["K"], cut["I"]
    strip = np.stack([K, I], 2).reshape(FREE, -1, 3)        # K_0 I_0 K_1 I_1 ..
    lacks = np.zeros(len(P))
    move = np.zeros_like(P)
    z = strip[..., 2]
    for i in np.where((P[:, 2] < z[0].min() - 0.05) & (P[:, 2] > z[-1].max() + 0.05))[0]:
        r = np.clip((z > P[i, 2]).sum(0) - 1, 0, FREE - 2)
        c = np.arange(strip.shape[1])
        f = ((z[r, c] - P[i, 2]) / (z[r, c] - z[r + 1, c]))[:, None]
        a = (strip[r, c] * (1 - f) + strip[r + 1, c] * f)[:, :2]
        b = np.roll(a, -1, 0)
        x = P[i, :2]
        e = b - a
        t = np.clip(((x - a) * e).sum(1) / np.maximum((e * e).sum(1), 1e-9), 0, 1)
        to = x - (a + e * t[:, None])
        d = np.linalg.norm(to, axis=1)
        j = int(np.argmin(d))
        crossed = ((a[:, 1] > x[1]) != (b[:, 1] > x[1])) & (x[0] < e[:, 0] * (x[1] - a[:, 1]) / np.where(e[:, 1] == 0, 1e-9, e[:, 1]) + a[:, 0])
        inside = crossed.sum() % 2 == 1
        lacks[i] = least - d[j] if inside else least + d[j]
        if lacks[i] > 0:
            g = to[j] / max(d[j], 1e-6) * (1.0 if inside else -1.0)
            move[i, :2] = g * lacks[i]
    return lacks, move


def add_shorts(pattern, P, faces, mesh, cut):
    """Their render mesh, with turned leg hems. Returns the normals' place: the first vertex"""
    one = pattern["one"]
    first = mesh.add(P[one], pattern["uv"], -(P[one][:, 2] - cut["z_release"]), 0.0)
    mesh.faces.append(first[pattern["faces"]])
    n = og.vertex_normals(P, faces)
    after = {x: y for x, y in pattern["legs"]}
    some = {}
    for i, w in enumerate(one):
        some.setdefault(int(w), i)
    rim = {}
    for x in after:
        t = pattern["uv"][some[int(x)]]
        place = [P[x] - n[x] * 0.07 + np.array([0, 0, -0.05]), P[x] - n[x] * 0.14, P[x] - n[x] * 0.10 + np.array([0, 0, 1.4])]
        rim[x] = [first[some[int(x)]]] + list(mesh.add(np.array(place), np.array([t, t, t + np.array([0, 0.02])]), -(P[x][2] - cut["z_release"]), 0.0))
    quads = []
    for x, y in after.items():
        if y in rim:
            for i in range(3):
                quads += [(rim[y][i], rim[x][i], rim[x][i + 1]), (rim[y][i], rim[x][i + 1], rim[y][i + 1])]
    mesh.faces.append(np.array(quads))


def to_triangles(P, A, B, C):
    """Distances of the points P to the triangles (A, B, C): points x triangles"""
    ab, ac = B - A, C - A
    n = np.cross(ab, ac)
    n /= np.linalg.norm(n, axis=1, keepdims=True)
    edges = np.full((len(P), len(A)), 1e9)
    for X, Y in ((A, B), (B, C), (C, A)):
        d = Y - X
        t = np.clip(((P[:, None] - X[None]) * d[None]).sum(-1) / (d * d).sum(-1)[None], 0, 1)
        edges = np.minimum(edges, np.linalg.norm(P[:, None] - (X[None] + d[None] * t[..., None]), axis=-1))
    w = P[:, None] - A[None]
    d00, d01, d11 = (ab * ab).sum(1), (ab * ac).sum(1), (ac * ac).sum(1)
    d20, d21 = (w * ab[None]).sum(-1), (w * ac[None]).sum(-1)
    whole = d00 * d11 - d01 * d01
    v, u = (d11 * d20 - d01 * d21) / whole, (d00 * d21 - d01 * d20) / whole
    return np.where((v >= 0) & (u >= 0) & (u + v <= 1), np.abs((w * n[None]).sum(-1)), edges)


def panel_triangles(V, S, ST, faces, lines):
    """Per vertex the simulation triangle of its own panel, the nearest (0xFFFF: any). The engine takes the nearest of all, which between folded layers a few mm apart was the
    wrong layer for up to a quarter of a row under the release line: it goes elsewhere when the pleats open. lines: rows x pleats x (I a a a a K b I')"""
    out = np.full(len(V), 0xFFFF, np.uint16)
    pleat = np.arange(len(ST)) // 2 % PLEATS                        # (strips: rows of pleats, two triangles each)
    is_face = np.arange(len(ST)) < faces
    A, B, C = S[ST[:, 0]], S[ST[:, 1]], S[ST[:, 2]]
    for k in range(PLEATS):
        for mine, columns in ((np.where(is_face & (pleat == k))[0], slice(0, 6)), (np.where(~is_face & (pleat == (k + 1) % PLEATS))[0], slice(6, 8))):
            ids = lines[:, k, columns].ravel()
            out[ids] = mine[to_triangles(V[ids], A[mine], B[mine], C[mine]).argmin(1)]
    return out


def finish(cut, body, fields, pattern, covered):
    pos, tris, skin, marks = body
    scale = cut["scale"]
    mesh = Mesh()
    lines, first_free = panels(cut, mesh)
    P, _, _, F = mesh.arrays()
    normals = welded_normals(P, F)
    # (a pressed edge is sharp: shaded as the face it ends, all but the last of it. Half face, half folded-under panel, every edge had a light bevel like moulded plastic)
    edge_n = 0.92 * normals[lines[:, :, 4]] + 0.08 * normals[lines[:, :, 5]]
    normals[lines[:, :, 5]] = edge_n / np.linalg.norm(edge_n, axis=-1, keepdims=True)
    turned = hem(cut, mesh, lines, normals)
    waistband(cut, mesh)
    cloth_triangles = sum(len(f) for f in mesh.faces)
    cloth_vertices = mesh.count
    legs, leg_faces = shorts(pattern, body, fields, marks)
    for turn in range(10):
        lacks, move = under_cloth(cut, legs)
        cut.setdefault("shorts_out", int((lacks > 0.16).sum()))
        legs = legs + move
    # (sunk where nothing of the skin is drawn, last: what it is measured by above is its place on the skin)
    to_hem = cKDTree(legs[np.unique(pattern["legs"])]).query(legs)[0]
    legs = legs - (SHORTS_OFF + SHORTS_IN) * smooth((to_hem - 1.5) / 2.0)[:, None] * og.vertex_normals(legs, leg_faces)
    cut["shorts_left"] = [int((under_cloth(cut, legs)[0] > 0.16).sum()), round(float(np.linalg.norm(legs - cKDTree(pos).data[cKDTree(pos).query(legs)[1]], axis=1).min()), 2)]
    add_shorts(pattern, legs, leg_faces, mesh, cut)
    V, T, info, F = mesh.arrays()
    nor = welded_normals(V, F, np.arange(len(V)) >= cloth_vertices)
    nor[:len(normals)] = normals

    # ---- the simulation mesh, from two rows over the release line. Per pleat four particles: its knife edge (simulated; the end of the face before it), the inner fold as the
    # start of its face, and once more the knife edge and the inner fold as the ends of the folded-under panel: every panel has particles and so normals of its own
    K, I, down = cut["K"], cut["I"], cut["down"]
    k = np.arange(PLEATS)
    above = cut["sewn"][-2]
    strip = lambda K, I: np.stack([K, I, K, I], 1).reshape(-1, 3)
    S = [strip(above.at(k / PLEATS, STEP), above.at(k / PLEATS, STEP - SEWN_DEEP))]
    sim_down = [-(above.z - cut["z_release"])]
    want = 11                                               # (rows about 2.4 cm apart)
    for r in np.linspace(0, FREE - 1, want + 1).round().astype(int):
        S.append(strip(K[r], I[r]))
        sim_down.append(down[r])
    S, sim_down = np.array(S), np.array(sim_down)
    edge, face, back, inner = (np.arange(S.shape[0] * S.shape[1]).reshape(len(S), PLEATS, 4)[..., c] for c in range(4))

    def strips(left, right):
        """Two triangles a row and pleat, between two columns; the diagonals alternate"""
        a, b, d, e = left[:-1], right[:-1], left[1:], right[1:]
        even = ((np.arange(len(a))[:, None] + k[None]) % 2 == 0)[..., None]
        first, second = np.where(even, np.stack([a, b, e], -1), np.stack([a, b, d], -1)), np.where(even, np.stack([a, e, d], -1), np.stack([b, e, d], -1))
        return np.stack([first, second], 2).reshape(-1, 3)
    faces = strips(face, np.roll(edge, -1, 1))
    ST = np.concatenate([faces, strips(back, inner)])
    ring = strips(edge, np.roll(edge, -1, 1))
    folds = np.stack([edge, np.roll(edge, -1, 1), face, back, inner], -1)[1:].reshape(-1, 5)
    own_triangle = panel_triangles(V, S.reshape(-1, 3), ST, len(faces), np.concatenate([lines[first_free:], np.stack(turned)]))
    free_over, swing = 8.0 * scale, 24.0 * scale
    # (let go by degrees: free from the second row on, the front buckled under the sewn part at rest)
    limit = np.where(sim_down <= 0.01, 0.0, np.minimum(RAMP * (np.maximum(sim_down, 0.0) / scale) ** 2.5 * scale, swing))

    # ---- skin weights of its own (own_garments.finish: the skin's under each point with its helper joints' given to their joint, smoothed; from the hips down the cloth
    # before and behind a leg goes with that leg), on a grid of heights round the garment
    names = ["pelvis", "spine_01", "spine_02", "spine_03", "spine_04", "spine_05", "clavicle_l", "clavicle_r", "neck_01", "thigh_l", "thigh_r"]
    joint = np.array([og.main_joint(n, names) for n in skin.names])
    body_w = np.zeros((len(pos), len(names)))
    np.add.at(body_w, (np.arange(len(pos))[:, None], joint[skin.bones]), skin.weights)
    not_arm = np.where(skin.arm < 0.3)[0]
    rings = cut["upper"][:4] + cut["sewn"]
    grid_p = np.array([ring.at(k / PLEATS, 0.2) for ring in rings] + list(0.5 * (K + I)))
    grid_down = np.concatenate([[-(ring.z - cut["z_release"]) for ring in rings], down])
    _, near = cKDTree(pos[not_arm]).query(grid_p.reshape(-1, 3), k=3)
    own = body_w[not_arm[near]].mean(1).reshape(len(grid_p), PLEATS, -1)
    hang = np.clip(grid_down / down[-1], 0, 1)[:, None, None]
    first = smooth(hang / 0.35)
    blur = lambda rows, columns: ndimage.gaussian_filter(own, (rows, columns, 0), mode=("nearest", "wrap", "nearest"))
    own = blur(1.5, 0.6) * (1 - first) + blur(3.0, 1.2) * first
    z = grid_p[..., 2]
    below = smooth((marks["hip"] + 3.0 - z) / max(marks["hip"] - marks["crotch"] + 9.0, 4.0))[..., None]
    left = smooth(0.5 + grid_p[..., 0] / (2.0 * 6.5 * (marks["armpit"] / 116.4)))[..., None]
    leg = np.zeros_like(own)
    leg[..., 9:10], leg[..., 10:11] = left, 1.0 - left
    own = own * (1 - below) + leg * below
    own /= np.maximum(own.sum(-1, keepdims=True), 1e-6)
    # (the first hand's breadth under the sewn part keeps to the hips: with the thighs' whole turn, legs that come together from the pose it was cut in pushed the front's pleats
    # over each other by 2 cm, and it buckled)
    keep = 0.7 * (1.0 - smooth((grid_down / scale + 2.0) / 14.0))[:, None, None]
    own = own * (1.0 - keep) + np.eye(len(names))[0] * keep

    def weights_at(d, s):
        r = np.clip(np.interp(d, grid_down, np.arange(len(grid_down))), 0, len(grid_down) - 1.0001)
        c = np.mod(s, 1.0) * PLEATS
        r0, c0 = r.astype(int), c.astype(int) % PLEATS
        fr, fc = (r - r0)[:, None], (c - np.floor(c))[:, None]
        c1 = (c0 + 1) % PLEATS
        return (own[r0, c0] * (1 - fc) + own[r0, c1] * fc) * (1 - fr) + (own[r0 + 1, c0] * (1 - fc) + own[r0 + 1, c1] * fc) * fr
    share_at = lambda d: smooth((d + 1.0) / (6.0 * scale))
    W = weights_at(info[:, 0], info[:, 1])
    share = share_at(info[:, 0])
    share[cloth_vertices:] = SHORTS_MARK                            # (the shorts go with the skin)
    _, near = cKDTree(pos[not_arm]).query(V[cloth_vertices:], k=1)
    W[cloth_vertices:] = body_w[not_arm[near]]
    sim_s = np.tile(np.repeat(k / PLEATS, 4), len(S))
    sim_d = np.repeat(sim_down, 4 * PLEATS)

    # ---- the skin under it: none under the waistband, the faces over the hips and the shorts; drawn in a little on the thighs under the free part
    trunk = skin.arm < 0.35
    low = legs[np.unique(pattern["legs"])]
    band_top = np.array([cut["upper"][0].at(s, 0.0, cut["z_top"]) for s in np.linspace(0, 1, 160, endpoint=False)])
    # (at the shorts' legs it ends sooner: a heavy thigh came through the skirt there in a deep bend)
    to_edge = np.minimum(cKDTree(band_top).query(pos)[0], 1.2 + 2.0 * np.maximum(cKDTree(low).query(pos)[0] - 0.3, 0.0))
    used = np.zeros(len(pos), bool)
    whole = covered["f"][:, 0] == 0.0
    used[covered["a"][whole]] = True
    # (from the shorts' upper part to the waistband by height; the shorts' own vertices whatever their height)
    over = trunk & (pos[:, 2] > marks["waist"] - 11.0 * scale) & (pos[:, 2] < cut["z_top"])
    value = np.where(used | over, 1.0 - smooth((to_edge - 1.2) / 1.8), 1.0)
    hung = trunk & (pos[:, 2] > cut["z_hem"]) & (pos[:, 2] < cut["z_release"])
    value = np.where(hung, np.minimum(value, 1.0 - 0.45 * smooth((pos[:, 2] - cut["z_hem"] - 1.0) / 5.0)), value)
    value = np.where(value < 0.05, 0.0, value)
    _, same = np.unique(np.round(pos * 100).astype(np.int64), axis=0, return_inverse=True)
    most = np.zeros(same.max() + 1)
    np.maximum.at(most, same.ravel(), value)
    value = most[same.ravel()]

    return dict(V=V, N=nor, T=T, F=F, share=share, names=names, W=W, S=S.reshape(-1, 3), ST=ST, own_triangle=own_triangle, limit=np.repeat(limit, 4 * PLEATS),
                sim_share=share_at(sim_d), SW=weights_at(sim_d, sim_s), skin=value, normal_triangles=len(ST), sim_ring=ring, folds=folds, fold_rule=np.array([FACE_OVER_UNDER, STEP, OPEN]), second=cloth_triangles, cloth_vertices=cloth_vertices)


def make(job):
    kind, weights, out, npz, saved = job
    og.SAVED = saved
    skin = og.Skin(weights)
    landmarks = og.Landmarks(skin)
    reference, tris = og.load_body(og.REFERENCE)
    base = landmarks.of(reference)
    uv = np.fromfile(os.path.join(saved, "MwhP2", "bt_%s_body_uv.bin" % og.REFERENCE), np.float32).reshape(-1, 2).astype(np.float64)
    pos, tris = og.load_body(kind)
    head = og.load_body(kind, "face")
    marks = landmarks.of(pos)
    scale = (marks["armpit"] - marks["knee"]) / (base["armpit"] - base["knee"])
    fields = og.Fields(pos, tris, skin, marks, marks["knee"] - 12.0, head)
    cut = drape(fields, marks, scale)
    # (the shorts are there for the hem that flies up: they end a little over the crotch. Further up nothing shows but the skirt, and shorts there came through it over a lifted
    # thigh; the skin is not drawn from the waistband down to their legs' hems)
    pattern, covered = (shorts_pattern(skin, marks, pos, tris, uv, cut["z_hem"], scale, high) for high in (marks["crotch"] + 4.5 * scale, marks["waist"] - 10.0 * scale))
    m = finish(cut, (pos, tris, skin, marks), fields, pattern, covered)
    og.write(os.path.join(out, "%s_%s.mwhg" % (NAME, kind)), m)
    if npz:
        np.savez(os.path.join(out, "%s_%s.npz" % (NAME, kind)), body=pos, body_tris=tris, K=cut["K"], I=cut["I"], z=np.array([cut["z_top"], cut["z_band"], cut["z_release"], cut["z_hem"]]),
                 **{k: v for k, v in m.items() if isinstance(v, (np.ndarray, int))})
    K, I, p = cut["K"], cut["I"], cut["p"]
    spacing = np.linalg.norm(np.roll(K, -1, 1) - K, axis=2) / p
    face = np.linalg.norm(np.roll(K, -1, 1) - I, axis=2) / (1.5 * p)
    solid = fields.solid
    return kind, dict(vertices=len(m["V"]), triangles=len(m["F"]), shorts=len(m["V"]) - m["cloth_vertices"], particles=len(m["S"]), free=int((m["limit"] >= 0.5).sum()) // 4, p=round(p, 2),
                      hem_cm=round(float(np.linalg.norm(np.roll(K[-1], -1, 0) - K[-1], axis=1).sum()), 1), hem_open=[round(float(np.percentile(spacing[-1], q)), 2) for q in (0, 50, 100)],
                      face_stretch=[round(float(np.percentile(face[1:], q)), 3) for q in (0, 1, 50, 99, 100)], turned=list(cut["turned"]) + [folds_turned(cut)], shorts_out=[cut["shorts_out"]] + cut["shorts_left"], shorts_over_hem=round(float(m["V"][m["cloth_vertices"]:, 2].min() - K[-1, :, 2].max()), 1),
                      off_skin=[round(float(np.percentile(fields.tree.query(X.reshape(-1, 3))[0], q)), 2) for X in (cut["I"], np.array([r.at(np.arange(96) / 96.0) for r in cut["sewn"]])) for q in (0, 2)],
                      gap=[round(float(solid(K.reshape(-1, 3)).min()), 2), round(float(solid(I.reshape(-1, 3)).min()), 2)],
                      z=[round(float(cut[k]), 1) for k in ("z_top", "z_band", "z_release", "z_hem")], skin_culled=int((m["skin"] <= 0.1).sum()),
                      marks={k: round(v, 1) for k, v in marks.items()})


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--weights", required=True)
    p.add_argument("--out", required=True)
    p.add_argument("--saved", default=og.SAVED, help="the project's Saved folder (MwhP2/bt_<type>_body_*.bin)")
    p.add_argument("--types", default=",".join(og.TYPES))
    p.add_argument("--npz", action="store_true", help="the arrays too, for pleats_view.py")
    p.add_argument("--jobs", type=int, default=6)
    p.add_argument("--textures", default="", help="draw its textures into this folder (pleats_textures.py)")
    a = p.parse_args()
    os.makedirs(a.out, exist_ok=True)
    jobs = [(kind, a.weights, a.out, a.npz, a.saved) for kind in a.types.split(",") if kind]
    file = os.path.join(a.out, NAME + "_report.json")
    report = json.load(open(file)) if os.path.exists(file) else {}

    def told(kind, r):
        report[kind] = r
        print(kind, " ".join("%s=%s" % (k, r[k]) for k in ("vertices", "shorts", "particles", "free", "p", "hem_cm", "hem_open", "face_stretch", "turned", "shorts_out", "shorts_over_hem", "off_skin", "gap", "z")), flush=True)
    if a.jobs > 1 and len(jobs) > 1:
        with multiprocessing.Pool(min(a.jobs, len(jobs))) as pool:
            for kind, r in pool.imap(make, jobs):
                told(kind, r)
    else:
        for job in jobs:
            told(*make(job))
    json.dump(report, open(file, "w"), indent=1)
    if a.textures:
        import pleats_textures
        pleats_textures.draw(a.textures)


if __name__ == "__main__":
    main()
