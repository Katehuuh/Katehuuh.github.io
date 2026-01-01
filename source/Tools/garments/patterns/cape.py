"""The game's own hooded cape (Docs/CYCLE8.md, "Clothes"): to the hips, closed at the neck with one toggle, an outer layer over a top. Our own design, made
here from the 18 fixed bodies; no part of it is from anyone else's garment. It uses own_garments.py as a library (the bodies, the drape's solver, the
file's format) and is a module of its own, with its own bake:

  python patterns/cape.py --weights <prefix of an mwh.outfitdump> --out <folder> [--saved <the project's Saved>] [--types f_med_nrw,...] [--npz] [--jobs 3]
      about 75 s and 0.4 GB a body type; --again finishes anew what --npz left there (weights, limits, seams; 6 s a type)
  python patterns/cape_textures.py <folder> <folder>/tex
  python patterns/cape_view.py <folder> <folder of own_garments.py --npz> <out.jpg> f_med_nrw          (the dummy, dressed under it)
  MwhWardrobeData -Mode=OwnGarments -Garments=<...>/own_garments.json -Files=<folder> -Textures=<folder>/tex -Only=HoodedCape

The cut, for each body type:

  1. The neckline: a ring round the base of the neck, lower in front than behind.
  2. The pattern, measured on the body as it stands with its arms hanging (the fixed bodies hold them out: their shoulders are kept, the arms left out):
     every column of cloth runs from the neckline over the shoulder, the bust or the shoulder blades (a taut line in its plane) and then hangs to the
     hem, level at the hips, so the columns over the shoulders are the longest. The rows are as wide as the body is round where the cloth lies, and
     grow by CUT["slope"] cm for every cm they hang.
  3. The drape: that pattern laid over the body as it is fixed, arms out, and let fall (own_garments.drape) with the arms as part of the body: a tent
     over the arms, folds between them. The front is open from the neck down, a thin wedge keeps the fronts beside each other; only the neckline is held.
  4. The hood, worn down (cape_hood.py), and the toggle (cape_toggle.py).
  5. Finished: two fronts and a back in two halves with seams over the arms and down the back, every edge turned in (thickness and a facing), the hood's
     lining, skin weights of its own, a simulation mesh open in front, and how far each of its points may swing. The hood has no simulation of its own:
     what it lies on is held, and it follows that as skinned.

Writes <out>/HoodedCape_<type>.mwhg (own_garments.write: FOwnGarmentFile of MwhWardrobeData -Mode=OwnGarments) and, with --npz, the arrays for
cape_view.py and cape_textures.py."""
import argparse
import json
import multiprocessing
import os
import sys

import numpy as np
from scipy import ndimage
from scipy.interpolate import RegularGridInterpolator
from scipy.spatial import ConvexHull, cKDTree

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))
sys.path.insert(0, HERE)
import own_garments as og  # noqa: E402
import cape_hood  # noqa: E402
import cape_toggle  # noqa: E402

NAME = "HoodedCape"
N = og.N
VOXEL = og.VOXEL
smooth = og.smooth
ROWS = 64                 # rows of cloth from the neckline (row 0) to the hem (row ROWS)
FRONT = 45                # the column of the opening: no cloth; the front edges are the columns beside it
CUT = {
    "neck_ease": 1.3,     # the neckline stands this far off the neck (cm)
    "neck_rise": 2.7,     # ... this far over the shoulders' top at the sides (cm, times the body's scale)
    "neck_tilt": 0.30,    # ... and falls this much to the front (cm a cm)
    "ease": 1.4,          # the cloth lies this far off the skin: an outer layer, a top fits under it
    "hem_over_hip": 2.0,  # the hem's height over the hips' widest place with the arms hanging (cm, scaled)
    "slope": 3.4,         # cm of ring for every cm the cloth hangs
    "cap": 6.0,           # the arms' shoulders count as body down to this far over the armpit (cm, scaled)
    "hold_rows": 3,       # the neckline's rows that are sewn to the hood and stay
    "waves": (11, 12, 14), # the folds the drape starts with, round the cape
    "steps": 1300,
    "apart": 3.5,         # the fronts are kept this far (and the ease) off the middle at the hem (cm, scaled)
    "sector": 0.9,        # a panel's angle in the pattern's layout (radians: slope / 4)
    "facing": 2.2,        # the turned-in edge's width at the hem and the neckline (cm)
    "front_facing": 3.0,  # ... and down the front
    "toggle_at": 4.8,     # the toggle, this far under the neckline (cm, scaled)
    "sim_rows": 18,       # the simulation mesh's rows (3 cm apart, about)
    "past_hood": 3.2,     # the cape is held this far past the hood (cm, scaled)
    "front_keeps": 0.5,   # the front edges may swing this much of what the rest may
    "thick": 0.22,
    "free_from": 3.5,     # cm from the neckline where the cloth starts to move (scaled)
    "lies_most": 24.0,    # it lies on the body no further than this from the neckline (cm, scaled)
    "lying": 2.5,         # where it lies on the shoulders it may move this far (cm)
    "loose": 1.15,        # below, it may swing this many cm more for every cm it hangs
    "swing": 34.0,        # ... up to this (cm, scaled)
    "arm_share": 0.6,     # the cloth that hangs over an arm goes this much with it (the arm pushes it the rest of the way; over 0.5, by which the game knows it has arms inside)
    "fore_share": 0.4,    # ... below the elbow so much of that with the forearm (it turns about its own length too, which swings what hangs far off it)
    "arm_wide": 42.0,     # ... less and less to this many columns off the side
    "blend": (10.0, 9.0), # how wide the weights are smoothed round the cape, in columns: where it lies, where it hangs
}


# ---------------------------------------------------------------------------------------------------------------------
# The body, arms and neck too

class Solid:
    """The body as signed distance fields (cm, positive outside) as own_garments.Fields, with what a cape meets besides the trunk: full has the arms as the
    fixed body holds them and the neck; down has of the arms only the shoulders (the body as the cape is cut for: arms hanging)"""

    off_skin = og.Fields.off_skin

    def __init__(self, pos, tris, skin, marks, head, low, scale):
        arm = skin.arm
        is_trunk = (arm[tris] < 0.5).all(1)
        trunk, rest = tris[is_trunk], tris[~is_trunk]
        left = pos[rest].mean(1)[:, 0] > 0
        arms = (rest[left], rest[~left])
        legs = [trunk[(skin.leg[s][trunk] > 0.5).all(1)] for s in "lr"]
        self.top = float(pos[arm < 0.5, 2].max())
        self.x = np.arange(-56.0, 56.01, VOXEL)
        self.y = np.arange(-36.0, 44.01, VOXEL)
        self.z = np.arange(low, self.top + 16.0, VOXEL)
        gx, gy = np.meshgrid(self.x, self.y, indexing="ij")
        full = np.zeros(gx.shape + (len(self.z),), np.float32)
        down = np.zeros_like(full)
        cap = marks["armpit"] + CUT["cap"] * scale
        for k, z in enumerate(self.z):
            if z >= marks["crotch"] + 1.0:
                body = self.inside(og.slice_points(pos, trunk, z), gx, gy)
            else:
                body = self.inside(og.slice_points(pos, legs[0], z), gx, gy) | self.inside(og.slice_points(pos, legs[1], z), gx, gy)
            body |= self.inside(og.slice_points(head[0], head[1], z), gx, gy)
            both = self.inside(og.slice_points(pos, arms[0], z), gx, gy) | self.inside(og.slice_points(pos, arms[1], z), gx, gy)
            full[:, :, k] = body | both
            down[:, :, k] = body | both if z >= cap else body
        neck = head[0][:, 2] < self.top + 10.0
        self.normals = np.concatenate([og.vertex_normals(pos, tris), og.vertex_normals(*head)[neck]])
        self.pos = np.concatenate([pos, head[0][neck]])
        self.tree = cKDTree(self.pos)
        self.full = og.Fields.distance(self, full, 1.0)
        self.down = og.Fields.distance(self, down, 1.0)

    @staticmethod
    def inside(points, gx, gy):
        """The grid's places inside the points' hull (one slice of one part of the body)"""
        out = np.zeros(gx.shape, bool)
        if len(points) < 6:
            return out
        try:
            eq = ConvexHull(points).equations
        except Exception:
            return out
        lo, hi = points.min(0), points.max(0)
        i0, i1 = np.searchsorted(gx[:, 0], [lo[0], hi[0]])
        j0, j1 = np.searchsorted(gy[0], [lo[1], hi[1]])
        i0, j0, i1, j1 = max(i0 - 1, 0), max(j0 - 1, 0), min(i1 + 1, gx.shape[0]), min(j1 + 1, gx.shape[1])
        sub = np.stack([gx[i0:i1, j0:j1].ravel(), gy[i0:i1, j0:j1].ravel()], 1)
        out[i0:i1, j0:j1] = ((sub @ eq[:, :2].T + eq[:, 2]) <= 0).all(1).reshape(i1 - i0, j1 - j0)
        return out


def neckline(solid, head, scale):
    """The neckline's ring (N points) and the neck's middle (y): where a plane that falls to the front cuts the neck's base, a little off the skin"""
    s = og.slice_points(head[0], head[1], solid.top + 4.5 * scale)
    yc = 0.5 * float(s[:, 1].min() + s[:, 1].max())
    z0 = solid.top + CUT["neck_rise"] * scale
    a = 2.0 * np.pi * np.arange(N) / N
    r = np.arange(1.0, 24.0, 0.125)
    p = np.stack([np.outer(np.cos(a), r), yc + np.outer(np.sin(a), r), z0 - CUT["neck_tilt"] * np.outer(np.sin(a), r)], 2)
    v = solid.full(p.reshape(-1, 3)).reshape(N, len(r))
    rho = np.zeros(N)
    for c in range(N):
        out = np.where(v[c] >= CUT["neck_ease"])[0]
        k = int(out[0]) if len(out) else len(r) - 1
        if k == 0:
            rho[c] = r[0]
            continue
        t = np.clip((CUT["neck_ease"] - v[c, k - 1]) / max(v[c, k] - v[c, k - 1], 1e-6), 0, 1)
        rho[c] = r[k - 1] + 0.125 * t
    rho = ndimage.gaussian_filter1d(rho, 3.0, mode="wrap")
    return np.stack([rho * np.cos(a), yc + rho * np.sin(a), z0 - CUT["neck_tilt"] * rho * np.sin(a)], 1), yc


def parted(solid, ring, yc, hem, scale):
    """The body's field with a thin wedge standing in front of it, from under the toggle to the hem: the two fronts hang beside each other, never through each other"""
    f = solid.full
    x, y, z = np.meshgrid(*f.grid, indexing="ij", sparse=True)
    z0 = ring[FRONT, 2] - (CUT["toggle_at"] + 2.5) * scale
    apart = -CUT["ease"] + 0.15 + (CUT["apart"] * scale + CUT["ease"]) * np.clip((z0 - z) / (z0 - hem), 0, 1.3)    # (edge to edge under the toggle)
    wedge = np.maximum(np.maximum(np.abs(x) - apart, z - z0), yc - y)
    return RegularGridInterpolator(f.grid, np.minimum(f.values, wedge), bounds_error=False, fill_value=20.0)


def taut(field, ring, yc, floor, level):
    """Per column the taut line in its upright plane from the neckline's point outward over the body down to where it hangs free: (rho, z) points"""
    a = 2.0 * np.pi * np.arange(N) / N
    grid = np.arange(0.0, 62.01, 0.25)
    out = []
    for c in range(N):
        rn, zn = float(np.hypot(ring[c, 0], ring[c, 1] - yc)), float(ring[c, 2])
        zz = np.arange(zn + 0.5, floor - 0.26, -0.25)
        rho = grid[grid > rn + 0.2]
        p = np.empty((len(rho), len(zz), 3))
        p[..., 0] = rho[:, None] * np.cos(a[c])
        p[..., 1] = yc + rho[:, None] * np.sin(a[c])
        p[..., 2] = zz[None]
        v = field(p.reshape(-1, 3)).reshape(len(rho), len(zz))
        inside = v < level
        some = inside.any(1)
        first = inside.argmax(1)
        k = np.maximum(first, 1)
        i = np.arange(len(rho))
        v0, v1 = v[i, k - 1], v[i, k]
        h = zz[k - 1] + np.clip((v0 - level) / np.maximum(v0 - v1, 1e-6), 0, 1) * (zz[k] - zz[k - 1])
        h = np.where(first == 0, zz[0], h)
        hull = [(rn, zn)]
        for q in zip(rho[some], h[some]):
            while len(hull) >= 2 and (hull[-1][0] - hull[-2][0]) * (q[1] - hull[-2][1]) - (hull[-1][1] - hull[-2][1]) * (q[0] - hull[-2][0]) >= 0:
                hull.pop()
            hull.append(q)
        out.append(np.array(hull))
    return out


def hang(chain, length):
    """A column's points at the rows' distances along its taut line and, past its end, straight down: rho, z, and how far along it leaves the body"""
    line = np.vstack([chain, [chain[-1, 0], chain[-1, 1] - 300.0]])
    d = np.concatenate([[0.0], np.cumsum(np.linalg.norm(np.diff(line, axis=0), axis=1))])
    s = np.linspace(0.0, length, ROWS + 1)
    return np.interp(s, d, line[:, 0]), np.interp(s, d, line[:, 1]), d[-2]


def links(ids, w, t):
    """The cloth's links as own_garments.grid_links, with every edge's own length: w [row][column] to the next column, t [column] from row to row; none
    across the opening"""
    a, b, r, s = [], [], [], []

    def add(x, y, rest, k):
        m = (x >= 0) & (y >= 0)
        a.append(x[m]); b.append(y[m]); r.append(np.broadcast_to(rest, x.shape)[m]); s.append(np.full(int(m.sum()), k))
    for n, k in ((1, 1.0), (2, -0.08), (4, -0.12), (6, -0.12)):
        over = np.array([any((c + i) % N == FRONT for i in range(n + 1)) for c in range(N)])
        x = ids.copy()
        x[:, over] = -1
        add(x, np.roll(ids, -n, 1), (1.0 if n == 1 else 0.985) * sum(np.roll(w, -i, 1) for i in range(n)), k)
    add(ids[:-1], ids[1:], t[None, :], 1.0)
    for n, k in ((2, 0.10), (4, 0.15), (7, 0.15)):
        add(ids[:-n], ids[n:], 0.985 * n * t[None, :], -k)
    skew = np.sqrt(t[None, :] ** 2 + w[:-1] * w[1:])
    right = np.roll(ids, -1, 1)
    add(ids[:-1], right[1:], skew, 0.25)
    add(right[:-1], ids[1:], skew, 0.25)
    return [np.concatenate(x) for x in (a, b, r, s)]


class Cape:
    """What the design gives: P rows x N x 3 (NaN at the opening), ids, the pattern (w, t) and what was measured"""


def design(solid, marks, scale, head, seed=31):
    ring, yc = neckline(solid, head, scale)
    hem = marks["hip"] + CUT["hem_over_hip"] * scale
    a = 2.0 * np.pi * np.arange(N) / N
    rows = ROWS + 1
    # ---- the cut, on the body with its arms hanging
    cut = taut(solid.down, ring, yc, hem, CUT["ease"])
    reach = np.array([np.linalg.norm(np.diff(c, axis=0), axis=1).sum() for c in cut])
    length = ndimage.gaussian_filter1d(reach + np.array([c[-1, 1] for c in cut]) - hem, 4.0, mode="wrap")
    D = np.zeros((rows, N, 3))
    leaves = np.zeros(N)
    for c in range(N):
        rho, z, leaves[c] = hang(cut[c], length[c])
        s = np.linspace(0.0, length[c], rows)
        rho = rho + CUT["slope"] / (2.0 * np.pi) * np.maximum(s - leaves[c], 0.0)
        D[:, c] = np.stack([rho * np.cos(a[c]), yc + rho * np.sin(a[c]), z], 1)
    D = ndimage.gaussian_filter(D, (1.0, 2.5, 0), mode=("nearest", "wrap", "nearest"))
    w = np.linalg.norm(np.roll(D, -1, 1) - D, axis=2) * 1.02
    t = length / ROWS
    # ---- the start of the drape, on the body as it is fixed: each column's taut line over the arms too, a tent between them, the spare width as low waves
    lay = taut(solid.full, ring, yc, hem, CUT["ease"])
    rho, z, off = np.zeros((rows, N)), np.zeros((rows, N)), np.zeros(N)
    for c in range(N):
        rho[:, c], z[:, c], off[c] = hang(lay[c], length[c])
    for _ in range(3):
        rho = np.maximum(rho, ndimage.gaussian_filter(rho, (0, 5.0), mode=("nearest", "wrap")))
        z = np.maximum(z, ndimage.gaussian_filter(z, (0, 5.0), mode=("nearest", "wrap")))
    s = np.arange(rows)[:, None] * t[None, :]
    girth = np.linalg.norm(np.roll(np.stack([rho * np.cos(a), yc + rho * np.sin(a), z], 2), -1, 1) - np.stack([rho * np.cos(a), yc + rho * np.sin(a), z], 2), axis=2).sum(1)
    rng = np.random.default_rng(seed)
    wave = sum(rng.uniform(0.6, 1.0) * np.cos(n * a + rng.uniform(0, 2 * np.pi)) for n in CUT["waves"])
    wave /= np.abs(wave).max()
    spare = np.sqrt(np.maximum(w.sum(1) / np.maximum(girth, 1.0) - 1.0, 0.0))
    high = np.minimum(girth / (np.pi * float(np.mean(CUT["waves"]))) * spare, 3.0)
    rho = rho + high[:, None] * wave[None, :] * smooth((s - off[None, :]) / 8.0)
    P = np.stack([rho * np.cos(a), yc + rho * np.sin(a), z], 2)
    P[0] = ring
    ids = np.arange(rows * N).reshape(rows, N)
    ids[:, FRONT] = -1
    ids[ids >= 0] = np.arange(int((ids >= 0).sum()))
    have = ids >= 0
    held = np.zeros((rows, N), bool)
    held[:CUT["hold_rows"]] = True
    start = P[have]
    out = og.drape(start, held[have], links(ids, w, t), parted(solid, ring, yc, hem, scale), CUT["ease"], steps=CUT["steps"])
    out = solid.off_skin(out, CUT["ease"] - 0.4)
    P = np.full((rows, N, 3), np.nan)
    P[have] = out
    g = Cape()
    g.P, g.ids, g.w, g.t, g.length, g.leaves, g.yc, g.hem, g.scale = P, ids, w, t, length, leaves, yc, hem, scale
    flat = np.zeros((int(ids.max()) + 1, 3))
    flat[ids[have]] = P[have]
    q, _, _ = og.quads(ids)
    normals = og.vertex_normals(flat, og.quad_tris(q))
    g.hood, _, g.under = cape_hood.design(g, solid, normals)
    g.start_gap = float(solid.full(start).min())
    g.tent = girth
    return g


def slipped(g, pos):
    """How badly the drape went: the body's points outside the cape where it covers them (a front that slid off the hand it lay over hangs behind the arm), a front that hangs far
    off the middle, an edge drawn out"""
    have = g.ids >= 0
    flat = g.P[have]
    q, qr, qc = og.quads(g.ids)
    inner = (qr > 2) & (qr < len(g.P) - 2) & (np.abs(qc - FRONT) > 2)
    q = q[inner]
    centre = flat[q].mean(1)
    n = np.cross(flat[q[:, 2]] - flat[q[:, 0]], flat[q[:, 1]] - flat[q[:, 0]])
    n *= np.sign(np.einsum("ij,ij->i", n, og.vertex_normals(flat, og.quad_tris(og.quads(g.ids)[0]))[q[:, 0]]))[:, None]
    n /= np.maximum(np.linalg.norm(n, axis=1, keepdims=True), 1e-9)
    d, i = cKDTree(centre).query(pos, k=3)
    out = int(((np.einsum("ijk,ijk->ij", pos[:, None] - centre[i], n[i]).min(1) > 0.0) & (d[:, 0] < 2.5)).sum())
    apart = float(np.linalg.norm(g.P[-1, FRONT + 1] - g.P[-1, FRONT - 1]))
    pair = have & np.roll(have, -1, 1) & (np.arange(len(g.P)) > CUT["hold_rows"] + 1)[:, None]
    drawn = float((np.linalg.norm(np.roll(g.P, -1, 1) - g.P, axis=2) / g.w)[pair].max())
    return out + 10.0 * max(apart - 15.0 * g.scale, 0.0) + 50.0 * max(drawn - 1.45, 0.0)


# ---------------------------------------------------------------------------------------------------------------------
# Finishing

BONES = ["pelvis", "spine_01", "spine_02", "spine_03", "spine_04", "spine_05", "neck_01", "clavicle_l", "clavicle_r", "upperarm_l", "upperarm_r", "lowerarm_l", "lowerarm_r"]


def joint_of(name):
    """The joint of BONES a bone's skin goes with for the cape: a hand's with its forearm, a helper's with what it hangs from, the legs' with the pelvis"""
    side = name[-2:] if name.endswith(("_l", "_r")) else ""
    if side and name.startswith(og.ARMS):
        return BONES.index(("upperarm" if name.startswith("upperarm") else "lowerarm") + side)
    if side and name.startswith("clavicle"):
        return BONES.index("clavicle" + side)
    if name.startswith(("neck", "head")):
        return BONES.index("neck_01")
    if name.startswith("spine_0"):
        return BONES.index(name[:8])
    return 0


def layout_of(g, hood):
    """Every piece's points in the pattern's layout (cm, the texture's side = size): the front, the back and the hood lie there once, for the wearer's two sides"""
    rows = len(g.P)
    down = np.arange(rows) * float(g.t.mean())
    both = 0.5 * (g.w + g.w[:, (89 - np.arange(N)) % N])                # (edge c -> c + 1, its mirror image is edge 89 - c)
    out = {}
    for piece, cols in (("front", np.arange(FRONT + 1, 91)), ("back", np.arange(135, 89, -1))):
        edges = cols[:-1] if piece == "front" else cols[1:]
        across = np.concatenate([np.zeros((rows, 1)), np.cumsum(both[:, edges], 1)], 1)
        rho0 = max(across[-1, -1] / CUT["sector"] - down[-1], 6.0)      # (a sector of a ring: its straight side is the front edge, the middle of the back)
        rho = rho0 + down[:, None]
        out[piece] = np.stack([rho * np.sin(across / rho), rho * np.cos(across / rho) - rho0], 2)
    H = hood
    half = cape_hood.COLUMNS // 2
    wide, tall = np.linalg.norm(np.diff(H, axis=1), axis=2), np.linalg.norm(np.diff(H, axis=0), axis=2)
    wide, tall = 0.5 * (wide + wide[:, ::-1]), 0.5 * (tall + tall[:, ::-1])
    x = np.concatenate([np.zeros((len(H), 1)), np.cumsum(wide[:, half:], 1)], 1) + 0.5 * wide[:, half - 1:half]
    y = np.concatenate([np.cumsum(tall[::-1], 0)[::-1], np.zeros((1, tall.shape[1]))], 0)[:, half:]        # (from the rim up to the neckline's seam)
    out["hood"] = np.stack([x, y], 2)
    out["lining"] = 0.5 * out["hood"][:, 1::2]
    over = wide[:, half - 1]                                            # (the middle lies between two columns: one side takes that strip whole)
    place, right, below = {}, 0.0, 0.0
    margin = 2.5
    for piece in ("front", "back"):
        lo, hi = out[piece].reshape(-1, 2).min(0), out[piece].reshape(-1, 2).max(0)
        out[piece] = out[piece] - lo + np.array([right + margin, margin])
        right += hi[0] - lo[0] + 2 * margin
        below = max(below, hi[1] - lo[1] + 2 * margin)
    size, right = right, 0.0
    deepest = below
    for piece in ("hood", "lining"):
        lo, hi = out[piece].reshape(-1, 2).min(0), out[piece].reshape(-1, 2).max(0)
        out[piece] = out[piece] - lo + np.array([right + margin, below + margin])
        right += hi[0] - lo[0] + 2 * margin
        deepest = max(deepest, below + hi[1] - lo[1] + 2 * margin)
    out["hood_over"] = out["hood"][:, :1] - np.stack([over, np.zeros_like(over)], 1)[:, None]
    out["horn"] = np.array([right + margin, below + margin])
    out["size"] = float(max(size, right + 16.0, deepest))
    return out


def finish(g, body, layout=None):
    pos, tris, skin, marks = body
    P, ids, scale = g.P, g.ids, g.scale
    rows = len(P)
    have = ids >= 0
    n_cape = int(ids.max()) + 1
    H = g.hood[:, ::-1]                                                 # (its columns the other way round: its outside is the side that is seen)
    n_hood = H.shape[0] * H.shape[1]
    flat = np.zeros((n_cape + n_hood, 3))
    flat[ids[have]] = P[have]
    flat[n_cape:] = H.reshape(-1, 3)
    hid = n_cape + np.arange(n_hood).reshape(H.shape[:2])
    q, qr, qc = og.quads(ids)
    hq = np.stack([hid[:-1, :-1], hid[:-1, 1:], hid[1:, 1:], hid[1:, :-1]], -1).reshape(-1, 4)
    normal = og.vertex_normals(flat, og.quad_tris(np.concatenate([q, hq])))
    s_of = np.arange(rows)[:, None] * g.t[None, :]                      # cm from the neckline along the pattern
    lay = layout or layout_of(g, H)
    size = lay["size"]

    # ---- the pieces: (name, the grid of points, their places in the layout); the seams (over the arms, down the back, the hood's middle) are cut there
    half = H.shape[1] // 2
    front_r, back_r = np.arange(FRONT + 1, 91), np.arange(90, 136)
    front_l, back_l = np.arange(0, FRONT), np.arange(135, 181) % N
    pieces = [("front", ids[:, front_l], lay["front"][:, ::-1]), ("front", ids[:, front_r], lay["front"]),
              ("back", ids[:, back_r], lay["back"][:, ::-1]), ("back", ids[:, back_l], lay["back"]),
              ("hood", hid[:, :half], lay["hood"][:, ::-1]), ("hood", hid[:, half - 1:], np.concatenate([lay["hood_over"], lay["hood"]], 1))]
    names = ["front", "back", "hood", "lining", "horn", "tab", "cord"]
    pos_out, nor_out, uv_out, src, kind_of = [], [], [], [], []

    def add(p, n, t, s, k):
        pos_out.append(np.asarray(p, float)); nor_out.append(np.asarray(n, float)); uv_out.append(np.asarray(t, float) / size); src.append(int(s)); kind_of.append(names.index(k))
        return len(pos_out) - 1
    faces, edge_vertex, first_of, inward = [], {}, {}, {}

    def close(vid, points):
        """The faces of a grid of vertices, and which vertices lie on which edge of which points"""
        for r in range(vid.shape[0] - 1):
            for k in range(vid.shape[1] - 1):
                cs = [vid[r, k], vid[r, k + 1], vid[r + 1, k + 1], vid[r + 1, k]]
                faces.append((cs[0], cs[1], cs[2])); faces.append((cs[0], cs[2], cs[3]))
                if points is not None:
                    ws = [points[r, k], points[r, k + 1], points[r + 1, k + 1], points[r + 1, k]]
                    for i in range(4):
                        edge_vertex[(ws[i], ws[(i + 1) % 4])] = (cs[i], cs[(i + 1) % 4])
    lines = []
    for name, points, uv in pieces:
        vid = np.zeros(points.shape, int)
        for r in range(points.shape[0]):
            for k in range(points.shape[1]):
                x = points[r, k]
                vid[r, k] = add(flat[x], normal[x], uv[r, k], x, name)
                first_of.setdefault(x, vid[r, k])
        close(vid, points)
    outer = len(pos_out)

    # ---- the hood's lining, seen in the open pouch: every second column, just inside
    thick = CUT["thick"]
    for side in (0, 1):
        cols = np.arange(half - 2, -1, -2) if side == 0 else np.arange(half + 1, 2 * half, 2)
        cols = np.sort(cols)
        uv = lay["lining"][:, ::-1] if side == 0 else lay["lining"]
        middle = 0.5 * (H[:, half - 1] + H[:, half])
        mid_n = normal[hid[:, half - 1]] + normal[hid[:, half]]
        mid_n /= np.maximum(np.linalg.norm(mid_n, axis=1, keepdims=True), 1e-9)
        # (the two sides meet in the middle: a column of points of its own there)
        k_all = ([(c, None) for c in cols] + [(half - 1, 1)]) if side == 0 else ([(half, 1)] + [(c, None) for c in cols])
        vid = np.zeros((H.shape[0], len(k_all)), int)
        for r in range(H.shape[0]):
            for j, (c, m) in enumerate(k_all):
                x = hid[r, c]
                p, n = (middle[r], mid_n[r]) if m else (flat[x], normal[x])
                inner = uv[r, min(j, uv.shape[1] - 1)] if side == 0 else (uv[r, j - 1] if j else uv[r, 0] - np.array([0.4, 0.0]))
                if side == 0 and m:
                    inner = uv[r, -1] - np.array([0.4, 0.0])
                vid[r, j] = add(p - n * thick, -n, inner, x, "lining")
        close(vid[:, ::-1], None)

    # ---- the edges: over the edge, the cloth's thickness, and a facing inside (the hood's rim: only over to the lining; its seam at the neck is in the cape's)
    every = np.concatenate([q, hq])
    edge = {}
    for a, b, e, d in every:
        for x, y in ((a, b), (b, e), (e, d), (d, a)):
            edge[(x, y)] = edge.get((x, y), 0) + 1
    seam = set(hid[0].tolist())
    border = [(x, y) for (x, y) in edge if (y, x) not in edge and not (x in seam and y in seam)]
    into = np.zeros_like(flat)
    for a, b, e, d in every:
        centre = (flat[a] + flat[b] + flat[e] + flat[d]) / 4
        for x in (a, b, e, d):
            into[x] += centre - flat[x]
    after = {x: y for x, y in border}
    before = {y: x for x, y in border}
    rim = {}
    at_front = {int(x) for c in (FRONT - 1, FRONT + 1) for x in ids[:, c]}
    for x in set(after) | set(before):
        t = flat[after.get(x, x)] - flat[before.get(x, x)]
        t /= max(np.linalg.norm(t), 1e-9)
        v = into[x] - t * np.dot(into[x], t)
        v -= normal[x] * np.dot(v, normal[x])
        v /= max(np.linalg.norm(v), 1e-9)
        base = uv_out[first_of[x]] * size
        n = normal[x]
        name = names[kind_of[first_of[x]]]
        wide = 0.0 if x >= n_cape else CUT["front_facing"] if x in at_front else CUT["facing"]
        rim[x] = [add(flat[x] - v * 0.10 - n * 0.5 * thick, -v, base, x, name), add(flat[x] - n * thick, -n, base, x, name)]
        if wide:
            rim[x].append(add(flat[x] + v * wide - n * thick, -n, base + np.array([0.0, 0.6]), x, name))
    for x, y in border:
        ox, oy = edge_vertex[(x, y)]
        up, vp = [ox] + rim[x], [oy] + rim[y]
        for i in range(min(len(up), len(vp)) - 1):
            faces.append((vp[i], up[i], up[i + 1])); faces.append((vp[i], up[i + 1], vp[i + 1]))

    # ---- skin weights of its own. Where it lies: the body's under each point, its helper joints' given to the joint they hang from, smoothed. Where it hangs: the trunk's,
    # and round each side the arm's, most over the arm and none at the fronts and the middle of the back, in an even ramp. The arm inside pushes the rest of the way: with
    # all of its weight the cloth beside a raised arm was drawn out to five times its length
    joint = np.array([joint_of(n) for n in skin.names])
    body_w = np.zeros((len(pos), len(BONES)))
    np.add.at(body_w, (np.arange(len(pos))[:, None], joint[skin.bones]), skin.weights)
    _, near = cKDTree(pos).query(flat[:n_cape], k=3)
    grid = np.zeros((rows, N, len(BONES)))
    grid[have] = body_w[near].mean(1)[ids[have]]
    known = have.astype(float)[..., None]

    def blur(sigma_rows, sigma_columns, w):
        mode = ("nearest", "wrap", "nearest")
        out = ndimage.gaussian_filter(grid * known * w, (sigma_rows, sigma_columns, 0), mode=mode)
        return out / np.maximum(out.sum(-1, keepdims=True), 1e-6)
    upper, lower = [np.array([BONES.index(b + "_" + s) for s in "lr"]) for b in ("upperarm", "lowerarm")]
    arm = np.isin(np.arange(len(BONES)), np.concatenate([upper, lower]))
    # (down to where the cloth lies on the body, evenly round the cape: a column whose taut line touches a hip or an arm again further down hangs above that all the same)
    lie = np.minimum(ndimage.minimum_filter1d(g.leaves, 31, mode="wrap"), CUT["lies_most"] * scale)
    lie = ndimage.gaussian_filter1d(lie, 8.0, mode="wrap")
    lying = blur(2.0, CUT["blend"][0], 1.0)
    hanging = blur(4.0, CUT["blend"][1], np.where(arm, 1e-4, 1.0))
    hanging[..., arm] = 0.0
    c = np.arange(N)
    for k, side in enumerate((0, 90)):
        off = np.minimum(np.abs(c - side), N - np.abs(c - side))
        # (how far down the elbow is: where the forearm's skin takes over under the columns over the arm)
        over = grid[:, off <= 8].mean(1)
        elbow = float(s_of[:, side][np.argmax(over[:, lower[k]] > np.maximum(over[:, upper[k]], 0.2))]) or 40.0 * scale
        fore = CUT["fore_share"] * smooth((s_of - elbow) / (16.0 * scale) + 0.5)
        w = CUT["arm_share"] * smooth(1.0 - off / CUT["arm_wide"])[None, :]
        hanging *= (1.0 - w)[..., None]
        hanging[..., upper[k]] += w * (1.0 - fore)
        hanging[..., lower[k]] += w * fore
    far = smooth((s_of - 0.75 * lie[None, :]) / np.maximum(0.45 * lie, 8.0)[None, :])[..., None]
    own = lying * (1 - far) + hanging * far
    own = ndimage.gaussian_filter(own * known, (2.0, 2.0, 0), mode=("nearest", "wrap", "nearest"))
    own /= np.maximum(own.sum(-1, keepdims=True), 1e-6)
    share_of = smooth((s_of - 0.5 * scale) / (4.0 * scale))
    share_flat, own_flat = np.ones(len(flat)), np.zeros((len(flat), len(BONES)))
    share_flat[ids[have]] = share_of[have]
    own_flat[ids[have]] = own[have]
    # (the hood goes with the cape it lies on)
    columns = cape_hood.columns()
    under = g.under
    for j, c in enumerate(columns):
        r = np.clip(under[:, j], 0, rows - 1.001)
        k = r.astype(int)
        own_flat[hid[:, len(columns) - 1 - j]] = own[k, c] * (1 - (r - k))[:, None] + own[k + 1, c] * (r - k)[:, None]
    share_flat[n_cape:] = np.repeat(smooth(np.linspace(0, 1, H.shape[0]) / 0.12), H.shape[1])

    # ---- the toggle: a piece of horn across the opening on two cords, each on a small leather tab sewn to its front; it stays where the neck holds the cloth
    r = int(round(CUT["toggle_at"] * scale / float(g.t.mean())))
    a, b = ids[r, FRONT - 1], ids[r, FRONT + 1]
    toggle_from, toggle_src = len(faces), int(b)
    cape_toggle.build(flat[ids[:, FRONT - 1]], flat[ids[:, FRONT + 1]], normal[ids[:, FRONT - 1]], normal[ids[:, FRONT + 1]], r, scale, lay["horn"], add, faces, toggle_src)
    own_flat[toggle_src] = 0.5 * (own_flat[a] + own_flat[b])

    V, F, src = np.array(pos_out), np.array(faces), np.array(src)
    T, kind_of = np.array(uv_out), np.array(kind_of)
    share, W = share_flat[src].copy(), own_flat[src].copy()
    is_toggle = kind_of >= names.index("horn")
    share[is_toggle] = 1.0

    # ---- (for the textures: the lines of the needlework in the layout, 0..1)
    needle = dict(
        front_edge=lay["front"][:, 0], front_hem=lay["front"][-1], front_neck=lay["front"][0], front_seam=lay["front"][:, -1],
        back_middle=lay["back"][:, 0], back_hem=lay["back"][-1], back_neck=lay["back"][0], back_seam=lay["back"][:, -1],
        hood_middle=0.5 * (lay["hood"][:, 0] + lay["hood_over"][:, 0]), hood_rim=lay["hood"][-1], hood_seam=lay["hood"][0], hood_front=lay["hood"][:, -1],
        lining_middle=lay["lining"][:, 0], lining_rim=lay["lining"][-1])
    needle = {"line_" + k: v / size for k, v in needle.items()}

    # ---- the simulation mesh: every third column and the two front edges, a row every 3 cm or so, from just over where the cloth is free
    free_from = CUT["free_from"] * scale
    first = max(int(free_from / float(g.t.mean())) - 2, 0)
    sim_rows = np.unique(np.round(np.linspace(first, rows - 1, CUT["sim_rows"])).astype(int)).tolist()
    cols = sorted((set(range(0, N, og.SIM_STEP)) - {FRONT}) | {FRONT - 1, FRONT + 1})
    S = P[np.ix_(sim_rows, cols)]
    sid = np.arange(S.shape[0] * S.shape[1]).reshape(S.shape[:2])
    st = []
    for r in range(len(sim_rows) - 1):
        for j in range(len(cols)):
            n = (j + 1) % len(cols)
            if cols[j] == FRONT - 1:
                continue
            a, b, e, d = sid[r, j], sid[r, n], sid[r + 1, n], sid[r + 1, j]
            st += [(a, b, e), (a, e, d)] if (r + j) % 2 == 0 else [(a, b, d), (b, e, d)]
    sim_s = s_of[np.ix_(sim_rows, cols)]
    swing = CUT["swing"] * scale
    # (the fronts stay together down to under the toggle)
    to_front = np.minimum(np.abs(np.array(cols) - FRONT), N - np.abs(np.array(cols) - FRONT)) * 2.0
    later = (CUT["toggle_at"] + 2.0 - CUT["free_from"]) * scale * np.exp(-(to_front / 14.0) ** 2)
    # (what the hood lies on is held, to a row of particles under the pouch's bottom: the hood has no cloth of its own, it follows the cape as skinned; riding on cloth
    # that moves, up to 8 cm off it, it crumpled with every crease)
    s_flat = np.zeros(n_cape)
    c_flat = np.zeros(n_cape, int)
    s_flat[ids[have]], c_flat[ids[have]] = s_of[have], np.nonzero(have)[1]
    _, on = cKDTree(flat[:n_cape]).query(flat[n_cape:])
    pouch = np.zeros(N)
    np.maximum.at(pouch, c_flat[on], s_flat[on])
    pouch = ndimage.gaussian_filter1d(ndimage.maximum_filter1d(pouch, 9, mode="wrap"), 2.0, mode="wrap") + CUT["past_hood"] * scale
    # (from there it gives a little where it lies on the shoulders, the chest and the back; from where it hangs its room grows with every cm)
    held = np.maximum(free_from + later, pouch[cols])[None, :]
    lies = np.maximum(lie[cols][None, :], held + 3.0 * scale)
    limit = CUT["lying"] * smooth((sim_s - held) / (lies - held)) + np.maximum(sim_s - lies + 2.0 * scale, 0.0) * CUT["loose"]
    limit = np.where(sim_s <= held, 0.0, np.minimum(limit, swing))
    # (nothing keeps one front from swinging through the other but the way it may go)
    limit *= 1.0 - (1.0 - CUT["front_keeps"]) * np.exp(-(to_front / 26.0) ** 2)[None, :]
    limit = np.where(sim_s <= free_from, 0.0, np.minimum(limit, swing))
    max_distance = limit.ravel()
    sim_share = share_of[np.ix_(sim_rows, cols)].ravel()
    SW = own[np.ix_(sim_rows, cols)].reshape(-1, len(BONES))

    # ---- how deep a point lies in from the open edges (coat.py's rule): its distance to the fronts and the hem less how far they swing there (cm). The hood and the toggle: as
    # the cape under them
    at_sim, at_limit = cKDTree(S.reshape(-1, 3)), limit.ravel()
    fronts = np.concatenate([P[:, FRONT - 1], P[:, FRONT + 1]])
    fronts = fronts[np.isfinite(fronts[:, 0])]
    hem_edge = np.array([P[np.nonzero(have[:, col])[0][-1], col] for col in np.nonzero(have.any(0))[0]])
    def in_from(edge, points):
        opens = 1.0 + at_limit[at_sim.query(edge)[1]]
        return np.concatenate([(np.linalg.norm(some[:, None] - edge[None], axis=2) - opens[None]).min(1) for some in np.array_split(points, max(len(points) // 1500, 1))])
    depth = np.minimum(in_from(fronts, flat[:n_cape]), in_from(hem_edge, flat[:n_cape]))
    deep_flat = np.zeros(len(flat))
    deep_flat[:n_cape] = depth
    deep_flat[n_cape:] = depth[on]
    cover = np.where(is_toggle, 0.0, deep_flat[src])
    cover = np.clip(np.round(10.0 * cover), 0, 255).astype(np.uint8)

    # ---- the skin under it: whole (an outer layer: what it covers is seen through its opening and under a flying hem), drawn in a little under the collar that stays
    value = np.ones(len(pos))
    d, near1 = cKDTree(flat[:n_cape]).query(pos)
    n_body = og.vertex_normals(pos, tris)
    front = np.einsum("ij,ij->i", flat[near1] - pos, n_body) > -0.3
    at_edge = np.array(sorted(x for x in after if x < n_cape))
    to_edge, _ = cKDTree(flat[at_edge]).query(pos)
    covered = front & (d < 3.5) & (s_flat[near1] < free_from + 1.5)
    value = np.where(covered, 1.0 - 0.5 * smooth((to_edge - 1.2) / 1.8), value)
    _, one = np.unique(np.round(pos * 100).astype(np.int64), axis=0, return_inverse=True)
    most = np.zeros(one.max() + 1)
    np.maximum.at(most, one.ravel(), value)
    value = most[one.ravel()]
    return dict(garment=NAME, V=V, N=np.array(nor_out), T=T, F=F, share=share, names=BONES, W=W, S=S.reshape(-1, 3), ST=np.array(st), limit=max_distance, sim_share=sim_share,
                SW=SW, skin=value, uv_cm=size, layout=lay, cover=cover, part=kind_of, part_names=np.array(names), layout_horn=lay["horn"], outer=np.array(outer), toggle_from=np.array(toggle_from), cloth=np.array(n_cape), **needle)


def measure(g, m, solid):
    """What a made cape measures (cm)"""
    P = g.P
    ok = g.ids >= 0
    wide = np.linalg.norm(np.roll(P, -1, 1) - P, axis=2)
    tall = np.linalg.norm(P[1:] - P[:-1], axis=2)
    pair = ok & np.roll(ok, -1, 1)
    sw = (wide / g.w)[pair]
    st = (tall / g.t[None, :])[ok[1:] & ok[:-1]]
    hem = P[-1]
    rho = np.hypot(hem[:, 0], hem[:, 1] - g.yc)
    mean = ndimage.gaussian_filter1d(np.where(np.isnan(rho), np.nanmean(rho), rho), 12.0, mode="wrap")
    dev = np.where(np.isnan(rho), 0.0, rho - mean)
    folds = int(((dev[:-1] <= 0) & (dev[1:] > 0)).sum())
    col = lambda c: [round(float(P[-1, c, 2]), 1), round(float(g.length[c]), 1)]
    return dict(
        vertices=len(m["V"]), triangles=len(m["F"]), particles=len(m["S"]), free=int((m["limit"] >= 0.5).sum()),
        neck_cm=round(float(g.w[0].sum()), 1), lying_cm=round(float(np.mean(g.leaves)), 1), hem_cm=round(float(g.w[-1].sum()), 1), tent_hem_cm=round(float(g.tent[-1]), 1),
        length=dict(front=round(float(g.length[FRONT + 1]), 1), side=round(float(g.length[0]), 1), back=round(float(g.length[135]), 1)),
        hem_z=dict(front=col(FRONT + 1)[0], side_l=col(0)[0], side_r=col(90)[0], back=col(135)[0], least=round(float(np.nanmin(hem[:, 2])), 1), most=round(float(np.nanmax(hem[:, 2])), 1)),
        opening_cm=[round(float(np.linalg.norm(P[r, FRONT + 1] - P[r, FRONT - 1])), 1) for r in (0, 8, 24, 44, ROWS)],
        wide=[round(float(np.percentile(sw, p)), 2) for p in (1, 50, 99)], tall=[round(float(np.percentile(st, p)), 2) for p in (1, 50, 99)],
        folds_at_hem=folds, fold_depth_cm=round(float(np.percentile(np.abs(dev), 90)), 1),
        least_gap_cm=round(float(solid.full(m["V"]).min()), 2), start_gap_cm=round(g.start_gap, 2), swing_most_cm=round(float(m["limit"].max()), 1),
        skin_drawn_in=int((m["skin"] < 0.95).sum()))


def make(job):
    kind, layout, weights, out, npz, again = job
    skin = og.Skin(weights)
    landmarks = og.Landmarks(skin)
    base = landmarks.of(og.load_body(og.REFERENCE)[0])
    pos, tris = og.load_body(kind)
    head = og.load_body(kind, "face")
    marks = landmarks.of(pos)
    scale = (marks["armpit"] - marks["knee"]) / (base["armpit"] - base["knee"])
    solid = Solid(pos, tris, skin, marks, head, marks["hip"] - 14.0, scale)
    file = os.path.join(out, "%s_%s.npz" % (NAME, kind))
    if again and os.path.exists(file):
        d = np.load(file)
        g = Cape()
        g.P, g.hood, g.under, g.w, g.t, g.length, g.leaves, g.tent = (d[k] for k in ("P", "hood", "under", "pattern_w", "pattern_t", "length", "leaves", "tent"))
        g.yc, g.hem, g.scale, g.start_gap = (float(x) for x in d["about"])
        g.ids = np.where(np.isnan(g.P[..., 0]), -1, 0)
        g.ids[g.ids >= 0] = np.arange(int((g.ids >= 0).sum()))
    else:
        # (a drape in which a front slid off a hand, or an edge was caught, is made again from other folds)
        g, worst = None, np.inf
        for seed in (31, 7, 12, 45, 3):
            other = design(solid, marks, scale, head, seed)
            bad = slipped(other, pos)
            if bad < worst:
                g, worst = other, bad
            if bad <= 0:
                break
            print(kind, "folds", seed, "slipped", round(bad, 1), flush=True)
        if npz:
            np.savez(file, P=g.P, hood=g.hood, under=g.under, pattern_w=g.w, pattern_t=g.t, length=g.length, leaves=g.leaves, tent=g.tent, about=np.array([g.yc, g.hem, g.scale, g.start_gap]))
    m = finish(g, (pos, tris, skin, marks), layout)
    og.write(os.path.join(out, "%s_%s.mwhg" % (NAME, kind)), m)
    if npz:
        np.savez(file, P=g.P, under=g.under, pattern_w=g.w, pattern_t=g.t, length=g.length, leaves=g.leaves, tent=g.tent, about=np.array([g.yc, g.hem, g.scale, g.start_gap]), body=pos, body_tris=tris, head=head[0], head_tris=head[1],
                 hood=g.hood, **{k: v for k, v in m.items() if isinstance(v, np.ndarray) or k == "uv_cm"})
    return kind, measure(g, m, solid), m["layout"]


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--weights", required=True)
    p.add_argument("--out", required=True)
    p.add_argument("--saved", default=og.SAVED, help="the project's Saved folder (MwhP2/bt_<type>_*.bin)")
    p.add_argument("--types", default=",".join(og.TYPES))
    p.add_argument("--npz", action="store_true")
    p.add_argument("--again", action="store_true", help="only finish anew what --npz left in --out (no drape)")
    p.add_argument("--jobs", type=int, default=6)
    a = p.parse_args()
    og.SAVED = a.saved
    os.makedirs(a.out, exist_ok=True)
    # (the reference body first: its pattern layout is every body's, for one set of textures)
    _, first, layout = make((og.REFERENCE, None, a.weights, a.out, a.npz, a.again))
    report = {og.REFERENCE: first}
    print(og.REFERENCE, json.dumps(first), flush=True)
    others = [(kind, layout, a.weights, a.out, a.npz, a.again) for kind in a.types.split(",") if kind != og.REFERENCE]
    if others:
        with multiprocessing.Pool(max(min(a.jobs, len(others)), 1), initializer=_saved, initargs=(a.saved,)) as pool:
            for kind, more, _ in pool.imap(make, others):
                report[kind] = more
                print(kind, json.dumps(more), flush=True)
    json.dump(report, open(os.path.join(a.out, NAME + "_report.json"), "w"), indent=1)


def _saved(path):
    og.SAVED = path


if __name__ == "__main__":
    main()
