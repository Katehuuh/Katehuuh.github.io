"""The Bell Blouse finished (blouse.py): from the draped grids to what the game needs: the render mesh (five pattern pieces laid out flat for the textures, the edges turned in),
the simulation mesh with how far each point may swing, the skin weights of the hanging parts, and how the body's skin is drawn under it."""
import numpy as np
from scipy import ndimage, sparse
from scipy.sparse.csgraph import dijkstra
from scipy.spatial import cKDTree

import blouse as bl
import own_garments as og

NAMES = ["pelvis", "spine_01", "spine_02", "spine_03", "spine_04", "spine_05", "clavicle_l", "clavicle_r", "neck_01", "upperarm_l", "lowerarm_l", "upperarm_r", "lowerarm_r"]
THICK = 0.18                              # how far the turned-in cloth lies behind the outside (cm)
SWING_BODY = {2: 18.0, 3: 7.0}            # how far the body's hem may leave its place (cm, reference body), by blouse.ROUND: at 18 the panel's side swung out past the forearm in the Run
SLEEVE_SLOPE, SLEEVE_MOST = 1.5, 50.0     # a sleeve's: so much for every cm from where it is held, bending off to the most. An arm lifted overhead lets the whole sleeve run down to
#                                           the shoulder: with less room its edges were pulled to 1.56 of their length (scratch model of the lifted arm), with this to 1.17
SIDE_FROM, SIDE_FADE = 0.45, 0.25         # the panels' sides (blouse.SIDE_SWING): from this share of the trunk's half width outwards, all of it this much further out
HELD = 5.0                                # cm from the yoke's seam down that keep their place
BELL = {2: (1.05, 26.0, 2.0), 3: (0.60, 12.0, 2.0)}   # by blouse.ROUND: slope, most, held. A tied sleeve's bell (blouse.SLEEVES): so much for every cm from the gathers under its band (held: so far from the band), bending off to
#                                           the most. 1.05: with the forearm level the bell hangs straight down from the band; with it overhead the hem comes down to the band, not past the elbow.
#                                           0.60 (round 3, the bell draped from a hanging arm): the hem keeps to the lower half of the forearm, and no point has the room to get to the arm's other side
SKIN_KEPT = {"hidden": (3.5, 3.0, 3.5), "flank": (11.0, 3.0, 6.0)}   # blouse.TRUNK: the trunk's skin is not drawn under cloth that may move less than the first (cm), and is drawn in as under
#                                           the rest of the hanging body from so much more on; the third: how far off the skin that cloth may hang at rest. "flank" (round 2, the default) reaches
#                                           down the sides (the outer half of the trunk's width) to where the arms press the panel into a heavy body's flank; the hem (may move 17.7 cm) cannot rise to where it begins
FACING = {"neck": 3, "hem": 2, "sleeve": 3}   # rows of the turned-in edges
smooth = og.smooth


def fan(widths, talls, cells, straight=False):
    """A piece laid flat: rows are arcs whose bend is how fast the piece widens; cells: per row the x of its points from the piece's middle line (cm)"""
    down = np.concatenate([[0], np.cumsum(talls)])
    bend = ndimage.gaussian_filter1d(np.gradient(widths, down) / widths, 2.0, mode="nearest")
    if straight:
        # (a piece that is gathered into a band and out of it again: as arcs its rows bend into each other there)
        bend = np.zeros(len(widths))
    uv = np.zeros((len(widths), cells.shape[1], 2))
    for r in range(len(widths)):
        k, x = bend[r], cells[r]
        if abs(k) < 1e-5:
            uv[r] = np.stack([x, np.full(len(x), down[r])], 1)
        else:
            uv[r] = np.stack([np.sin(x * k) / k, down[r] - (1 - np.cos(x * k)) / k], 1)
    return uv, down


class Piece:
    """A pattern piece: ids of its points (rows x columns, left to right seen from outside; -1: none), their places laid flat (cm), what the textures ask (lines)"""

    def __init__(self, ids, uv, across, down, code):
        self.ids, self.uv, self.across, self.down, self.code = ids, uv, across, down, code


def pieces(g):
    """The five kinds of pieces (the left sleeve has the right one's places, mirrored)"""
    n = bl.NU // 2
    out = {}

    def side_by_side(main, under, count):
        """x of a row's points: count cells of the main width, n cells of half the underarm on either side"""
        x = np.linspace(-0.5, 0.5, count + 1)[None] * main[:, None]
        step = (under / bl.NU)[:, None]
        left = x[:, :1] - step * np.arange(n, 0, -1)[None]
        return np.concatenate([left, x, -left[:, ::-1]], 1)
    body = g.ids["body"]
    total = body.shape[1]
    for name, start, count in (("front", 0, bl.NF), ("back", bl.NF + bl.NU, bl.NB)):
        cols = np.arange(start - n, start + count + n + 1) % total
        x = side_by_side(g.flat[name], g.flat["under"], count)
        uv, down = fan(g.flat[name], g.tall["body"][:, cols[n:-n - 1]].mean(1), x)
        out[name] = Piece(body[:, cols], uv, x, down, 0)
    cols = np.arange(-n, bl.NS + n + 1) % (bl.NS + bl.NU)
    x = side_by_side(g.flat["r"], g.flat["under_r"], bl.NS)
    uv, down = fan(g.flat["r"], g.tall["r"][:, :bl.NS].mean(1), x, straight=bl.SLEEVES == "tied" and bl.ROUND >= 3)
    out["r"] = Piece(g.ids["r"][:, cols], uv, x, down, 1)
    out["l"] = Piece(g.ids["l"][:, cols][:, ::-1], uv[:, ::-1], x[:, ::-1], down, 1)
    # the yoke, in halves from shoulder seam to shoulder seam
    P, Y = g.P, g.ids["yoke"]
    left, right = (bl.NF + bl.NS + bl.NB + bl.NS // 2) // 2, (bl.NF + bl.NS // 2) // 2
    for name, start in (("yoke_front", left), ("yoke_back", right)):
        cols = (start + np.arange(bl.NY // 2 + 1)) % bl.NY
        ids = np.concatenate([Y[:, cols], g.ids["ring"][:1, 2 * cols]])
        steps = np.linalg.norm(np.diff(P[ids], axis=1), axis=2)
        x = np.concatenate([np.zeros((len(ids), 1)), np.cumsum(steps, 1)], 1)
        x -= 0.5 * x[:, -1:]
        x = 0.5 * (x - x[:, ::-1])
        tall = np.linalg.norm(np.diff(P[ids], axis=0), axis=2).mean(1)
        uv, down = fan(x[:, -1] - x[:, 0], tall, x)
        out[name] = Piece(ids, uv, x, down, 2)
    return out


def pack(parts):
    """The pieces' places on one square (cm): the body side by side, the sleeve under them, the yoke's halves under it; the square's side"""
    gap = 3.0
    lo = {k: np.min(p.uv.reshape(-1, 2), 0) for k, p in parts.items()}
    hi = {k: np.max(p.uv.reshape(-1, 2), 0) for k, p in parts.items()}
    size = {k: hi[k] - lo[k] for k in parts}
    at = {"front": np.array([gap, gap])}
    at["back"] = np.array([2 * gap + size["front"][0], gap])
    y = 2 * gap + max(size["front"][1], size["back"][1])
    at["r"] = at["l"] = np.array([gap, y])
    y2 = y + size["r"][1] + gap
    at["yoke_front"] = np.array([gap, y2])
    at["yoke_back"] = np.array([2 * gap + size["yoke_front"][0], y2])
    side = max(max(at[k][0] + size[k][0], at[k][1] + size[k][1]) for k in parts) + gap
    return {k: parts[k].uv - lo[k] + at[k] for k in parts}, float(side)


def finish(g, body, layout=None):
    skin, k = body.skin, body.scale
    ring = g.ids["ring"]
    # ---- the yoke's points after the others
    n0 = len(g.P)
    g.ids["yoke"] = n0 + np.arange(bl.RY * bl.NY).reshape(bl.RY, bl.NY)
    g.P = P = np.concatenate([g.P, g.Y[:-1, ::2].reshape(-1, 3)])
    parts = pieces(g)
    if layout is None:
        layout = pack(parts)
    places, side = layout

    # ---- the faces of the welded surface and its normals, the yoke's and the gathered cloth's each its own
    def cells(ids):
        a, b, d, e = ids[:-1, :-1], ids[:-1, 1:], ids[1:, :-1], ids[1:, 1:]
        r, c = np.where((a >= 0) & (b >= 0) & (d >= 0) & (e >= 0))
        return r, c
    normal = {}
    welded = []
    for group, names in (("cloth", ("front", "back", "r", "l")), ("yoke", ("yoke_front", "yoke_back"))):
        T = []
        for name in names:
            ids = parts[name].ids
            r, c = cells(ids)
            T.append(og.quad_tris(np.stack([ids[r, c], ids[r, c + 1], ids[r + 1, c + 1], ids[r + 1, c]], 1)))
        normal[group] = og.vertex_normals(P, np.concatenate(T))
        welded.append(np.concatenate(T))
    # (the ring's points between the yoke's columns: the yoke's normal is their neighbours')
    odd = ring[0, 1::2]
    normal["yoke"][odd] = bl.unit(normal["yoke"][ring[0, ::2]] + normal["yoke"][np.roll(ring[0], -2)[::2]])

    # ---- render vertices, piece by piece, and the turned-in edges
    V, N, T, F, src, lines = [], [], [], [], [], []

    def add(p, n, t, s):
        V.append(p); N.append(n); T.append(t); src.append(s)
        return len(V) - 1
    into = {}
    for name, part in parts.items():
        ids, uv = part.ids, places[name]
        normals = normal["yoke" if name.startswith("yoke") else "cloth"]
        rows, cols = ids.shape
        vid = np.full(ids.shape, -1)
        for r in range(rows):
            for c in range(cols):
                if ids[r, c] >= 0:
                    vid[r, c] = add(P[ids[r, c]], normals[ids[r, c]], uv[r, c] / side, ids[r, c])
                    x = part.across[r]
                    have = np.where(ids[r] >= 0)[0]
                    lines.append((part.down[r], part.down[-1] - part.down[r], min(abs(x[c] - x[have[0]]), abs(x[have[-1]] - x[c])), x[c], part.code))
        r, c = cells(ids)
        if name.startswith("yoke"):
            # (the last row of cells meets the ring's: twice as many columns)
            keep = r < rows - 2
            r, c = r[keep], c[keep]
            first = ring_column(name)
            for j in range(cols - 1):
                m = ring[0, (first + 2 * j + 1) % bl.NC]
                mid = add(P[m], normal["yoke"][m], 0.5 * (uv[-1, j] + uv[-1, j + 1]) / side, m)
                lines.append((part.down[-1], 0.0, min(abs(part.across[-1, j] - part.across[-1, 0]), abs(part.across[-1, -1] - part.across[-1, j])), 0.5 * (part.across[-1, j] + part.across[-1, j + 1]), part.code))
                a, b, d, e = vid[rows - 2, j], vid[rows - 2, j + 1], vid[rows - 1, j], vid[rows - 1, j + 1]
                F.extend([(a, b, mid), (a, mid, d), (b, e, mid)])
        a, b, e, d = vid[r, c], vid[r, c + 1], vid[r + 1, c + 1], vid[r + 1, c]
        F.extend(np.stack([a, b, e], 1).tolist() + np.stack([a, e, d], 1).tolist())
        into[name] = vid
    outer = len(V)
    for name, part in parts.items():
        ids, uv, vid = part.ids, places[name], into[name]
        normals = normal["yoke" if name.startswith("yoke") else "cloth"]
        top = name.startswith("yoke")
        step = 1 if top else -1
        rows = np.arange(len(ids))[::step][:FACING["neck" if top else "sleeve" if name in "lr" else "hem"] + 1]
        cols = np.arange(ids.shape[1])
        strips = [vid[rows[0], cols]]
        edge = []
        for c in cols:
            p, q, n = P[ids[rows[0], c]], P[ids[rows[1], c]], normals[ids[rows[0], c]]
            w = bl.unit(p - q)
            edge.append(add(p + w * 0.07 - n * 0.5 * THICK, w, uv[rows[0], c] / side, ids[rows[0], c]))
        strips.append(np.array(edge))
        for i, r in enumerate(rows):
            # (the neckline's facing keeps its depth to its last row: under 1.2 mm the game does not take two sheets for layers of one cloth (MwhOutfitFit.cpp, LayerPartner), the row
            # skinned for itself and came out through the yoke at the shoulders in the deep bend and with the arms up: dark slits)
            deep = THICK if i < len(rows) - 1 or (top and bl.MEND) else 0.06
            strips.append(np.array([add(P[ids[r, c]] - normals[ids[r, c]] * deep, -normals[ids[r, c]], uv[r, c] / side, ids[r, c]) for c in cols]))
        for u, v in zip(strips[:-1], strips[1:]):
            for c in range(len(cols) - 1):
                quad = [(u[c], u[c + 1], v[c + 1]), (u[c], v[c + 1], v[c])]
                F.extend(quad if not top else [(x, z, y) for x, y, z in quad])
    V, N, T, F, src = np.array(V), np.array(N), np.array(T), np.array(F), np.array(src)

    # ---- how far each point is from the yoke's seam along the cloth
    ia, ib, _, length, stiff = g.links
    m = np.where(stiff > 0.9)[0]
    m = m[np.unique(np.minimum(ia[m], ib[m]) * n0 + np.maximum(ia[m], ib[m]), return_index=True)[1]]
    graph = sparse.coo_matrix((np.maximum(length[m], 1e-3), (ia[m], ib[m])), shape=(n0, n0)).tocsr()
    away = np.zeros(len(P))
    away[:n0] = dijkstra(graph, directed=False, indices=ring[0], min_only=True)
    sleeve_part = np.zeros(len(P))
    for s in "lr":
        sleeve_part[g.ids[s][bl.RR + 1:].ravel()] = 1.0
        inner = g.ids[s][:bl.RR + 1]
        sleeve_part[inner[inner >= 0]] = 0.5
    body_ids = g.ids["body"][bl.RR:]
    free = np.maximum(away - HELD * k, 0.0)
    most_body = (bl.BODY_SWING or SWING_BODY[bl.ROUND]) * k
    swing_body = 2 * most_body * smooth(0.5 * free / (28.0 * k))
    x = SLEEVE_SLOPE * free * smooth(free / (6.0 * k))
    swing_sleeve = x / (1.0 + (x / (SLEEVE_MOST * k)) ** 4) ** 0.25
    limit = np.where(sleeve_part == 1.0, swing_sleeve, np.minimum(swing_body, most_body))
    if bl.SLEEVES == "tied":
        # (a tied sleeve keeps its place from the yoke to the band and the gathers under it: the game skins it. The bell swings, more the further from the band)
        b = bl.RR + g.band_row
        from_band = np.zeros(len(P))
        from_band[:n0] = dijkstra(graph, directed=False, indices=np.concatenate([g.ids[s][b] for s in "lr"]), min_only=True)
        bell = np.zeros(len(P), bool)
        for s in "lr":
            bell[g.ids[s][b + 1:].ravel()] = True
        BELL_SLOPE, BELL_MOST, BELL_HELD = BELL[bl.ROUND]
        far = np.maximum(from_band - BELL_HELD * k, 0.0)
        x = BELL_SLOPE * far * smooth(far / (4.0 * k))
        limit = np.where(bell, x / (1.0 + (x / (BELL_MOST * k)) ** 4) ** 0.25, np.where(sleeve_part > 0.0, 0.0, limit))
    # (the skin under the cloth is hidden by the room as it was before the sides were cut: a hem that flies up at the front must not show it gone beside the hip)
    limit_skin = limit.copy()
    side_most = bl.SIDE_SWING if bl.ROUND >= 3 else 0.0
    if side_most > 0.0:
        # The panels' sides, where the arms swing past: less room than the front's and the back's middle. With the hem's 7 cm all round, the heavy body's forearm (its line 1.2 to
        # 2.8 cm from the cloth's place, its collider 3 to 4.6 cm thick) still had cloth on its outer side in 4 of 24 Run frames: a point needs the line's distance plus the arm's
        # thickness to get there. The outer part of the trunk's width at each height; the middle keeps its swing
        ids = body_ids[body_ids >= 0]
        zi = np.clip(np.round(P[ids, 2]).astype(int), 0, 255)
        half_w = np.zeros(256)
        np.maximum.at(half_w, zi, np.abs(P[ids, 0]))
        half_w = np.maximum.reduce([np.roll(half_w, s) for s in (-2, -1, 0, 1, 2)])
        to_side = smooth((np.abs(P[ids, 0]) / np.maximum(half_w[zi], 1.0) - SIDE_FROM) / SIDE_FADE)
        limit[ids] = np.minimum(limit[ids], limit[ids] + (side_most * k - limit[ids]) * to_side)
    # (own weights from the yoke's seam on. Over the first 14 cm, as it was, the gathers had those of the skin nearest to them, which beside the armpit is the trunk's for one fold and
    # the arm's for the next: up to 0.9 of the arm more within a centimetre, a hard dent beside the armpit with the arms down)
    share = smooth((away - 1.0 * k) / (8.0 * k)) if bl.MEND else smooth((away - 3.0 * k) / (11.0 * k))
    share[n0:] = 0.0

    # ---- its own skin weights: the trunk's joints for the body, by the way down the arm for the sleeves, evened over the cloth
    def joint(name):
        s = name[-2:]
        if s in ("_l", "_r"):
            if name.startswith("upperarm"):
                return NAMES.index("upperarm" + s)
            if name.startswith(og.ARMS):
                return NAMES.index("lowerarm" + s)
        return og.main_joint(name, NAMES) if not name.startswith(("thigh", "calf", "foot", "ball")) else 0
    joints = np.array([joint(n) for n in skin.names])
    body_w = np.zeros((len(body.pos), len(NAMES)))
    np.add.at(body_w, (np.arange(len(body.pos))[:, None], joints[skin.bones]), skin.weights)
    W = np.zeros((len(P), len(NAMES)))
    trunk = np.where(skin.arm < 0.2)[0]
    W[:] = body_w[cKDTree(body.pos).query(P, k=6)[1]].mean(1)
    low = np.unique(body_ids[body_ids >= 0])
    W[low] = body_w[trunk[cKDTree(body.pos[trunk]).query(P[low], k=6)[1]]].mean(1)
    for s in "lr":
        a, ids = body.arms[s], g.ids[s][bl.RR:]
        X = P[ids]
        on_top = X[:, bl.NS // 4:3 * bl.NS // 4 + 1].reshape(-1, 3)      # (the part that lies on the arm)
        line, at = a["line"], a["at"]
        near = np.array([p + np.clip(((on_top - p) @ (e - p)) / ((e - p) @ (e - p)), 0, 1)[:, None] * (e - p) for p, e in zip(line[:-1], line[1:])])
        d = np.linalg.norm(near - on_top, axis=2)
        seg = d.argmin(0)
        t = at[seg] + np.linalg.norm(near[seg, np.arange(len(seg))] - line[seg], axis=1)
        t = ndimage.gaussian_filter1d(t.reshape(len(ids), -1).mean(1), 1.5, mode="nearest")
        # (a tied sleeve's band and bell are the forearm's alone: one stiff joint carries the bell's limits and its colliders)
        fore = smooth((t - (at[1] - 6.0 * k)) / (9.0 * k)) if bl.SLEEVES == "tied" else smooth((t - (at[1] - 7.0 * k)) / (14.0 * k))
        w = np.zeros((len(ids), len(NAMES)))
        w[:, NAMES.index("upperarm_" + s)], w[:, NAMES.index("lowerarm_" + s)] = 1 - fore, fore
        # (tried for the tied sleeve: its first rows on the weights of the skin under them, going over to the stiff arm 8 or 14 cm down. No difference: that skin is the arm's already)
        W[ids[1:]] = w[1:, None]
    A = sparse.coo_matrix((np.ones(2 * len(m)), (np.concatenate([ia[m], ib[m]]), np.concatenate([ib[m], ia[m]]))), shape=(len(P), len(P))).tocsr()
    A = sparse.diags(1.0 / np.maximum(np.asarray(A.sum(1)).ravel(), 1.0)) @ A
    fixed = np.zeros(len(P), bool)
    fixed[n0:] = True
    for _ in range(24):
        W = np.where(fixed[:, None], W, 0.5 * W + 0.5 * (A @ W))
    W /= np.maximum(W.sum(1, keepdims=True), 1e-6)
    if bl.SLEEVES == "tied":
        for s in "lr":
            low_arm = g.ids[s][bl.RR + g.band_row - 1:].ravel()
            W[low_arm] = 0.0
            W[low_arm, NAMES.index("lowerarm_" + s)] = 1.0
    # (the mesh has to have room for the twelve joints the game may give a vertex: one point of the yoke, which takes none of these weights, names four that the skin under it has not)
    under_yoke = cKDTree(body.pos).query(P[n0:], k=3)[1]
    many = [len(np.unique(skin.bones[v][skin.weights[v] > 0.004])) for v in under_yoke]
    W[n0 + int(np.argmax(many))] = [0.4 if n == "pelvis" else 0.3 if n == "spine_01" else 0.15 if n.startswith("lowerarm") else 0.0 for n in NAMES]

    # ---- the simulation mesh: every third column, a row about every 3 cm, from a little over where the cloth is free
    SP = P.copy()
    R = P[ring]
    for r in range(4, bl.RR):
        # (the gathers under the yoke are finer than its cells: there it is the cloth's middle)
        R[r] = ndimage.gaussian_filter1d(P[ring[r]], 2.5, axis=0, mode="wrap")
        # (not where they are held: the game gives a particle the skin weights of the drawn point at its place, and beside the gathers, on no drawn point, it kept the nearest skin's:
        # they stood up to 2 cm off the drawn cloth, and where the free cloth began it went down a step)
        if not bl.MEND:
            SP[ring[r]] = R[r]
    upper = [6, 9, bl.RR]
    sim_id = np.full(len(P), -1)
    S, ST = [], []

    grids = []

    def coarse(ids, lower, flip):
        q = ids[np.ix_(upper + lower, np.arange(0, ids.shape[1], 3))]
        grids.append((ids, upper + lower, q, flip))
        for p in np.unique(q[q >= 0]):
            if sim_id[p] < 0:
                sim_id[p] = len(S)
                S.append(p)
        for r in range(len(q) - 1):
            for c in range(q.shape[1]):
                a, b, d, e = q[r, c], q[r, (c + 1) % q.shape[1]], q[r + 1, c], q[r + 1, (c + 1) % q.shape[1]]
                if min(a, b, d, e) < 0:
                    continue
                two = [(a, b, e), (a, e, d)] if (r + c) % 2 == 0 else [(a, b, d), (b, e, d)]
                ST.extend([(x, z, y) if flip else (x, y, z) for x, y, z in two])
    coarse(g.ids["body"], [bl.RR + x for x in (4, 8, 12, 16, 20, 23, 26, bl.RB)], False)
    sleeve_rows = (4, 8, 12, 16, 20, 24, 28, 32, bl.RS)
    if bl.SLEEVES == "tied":
        # (every fourth row down to the band, the band, the end of its gathers, then every other row of the bell: its folds are what moves. The gathers are finer than the cells:
        # there the particles are the cloth's middle, as under the yoke)
        b = g.band_row
        sleeve_rows = tuple(range(4, b - 2, 4)) + (b, b + 2) + tuple(range(b + 2 + bl.BELL_STEP, bl.RS - 1, bl.BELL_STEP)) + (bl.RS,)
        for s in "lr":
            for r in range(b - 1, bl.RS + 1):
                SP[g.ids[s][bl.RR + r]] = ndimage.gaussian_filter1d(P[g.ids[s][bl.RR + r]], 2.5 if r < b + 6 else 1.0, axis=0, mode="wrap")
    for s in "lr":
        coarse(g.ids[s], [bl.RR + x for x in sleeve_rows], s == "l")
    ride = drawn_from(P, SP[np.array(S)], sim_id, grids) if bl.MEND else None
    S, ST = np.array(S), sim_id[np.array(ST)]
    sim_limit = np.where(limit[S] < 0.15, 0.0, limit[S])
    # (its first two rows stand still on every body: the yoke's points are bound to the triangles between them, the nearest there are, and are skinned as those are. With a corner
    # that swings, they were drawn from the cloth, up to 16 cm along the triangle's plane: spikes round the neck)
    top = np.unique(np.concatenate([g.ids[x][upper[:2]].ravel() for x in ("body", "l", "r")]))
    sim_limit[np.isin(S, top[top >= 0])] = 0.0

    # ---- the skin under it: 0 culled (under the yoke and the gathers, 2 cm from the neckline), a value between: drawn in, 1 whole
    pos = body.pos
    welded = np.concatenate(welded)
    all_n = normal["cloth"].copy()
    all_n[n0:] = normal["yoke"][n0:]
    near_d, near = cKDTree(P).query(pos)
    n_body = og.vertex_normals(pos, body.tris)
    under = (np.einsum("ij,ij->i", P[near] - pos, n_body) > -0.3) & (near_d < 6.0)
    neck_line = cKDTree(P[g.ids["yoke"][0]])
    to_neck = neck_line.query(pos)[0]
    value = np.ones(len(pos))
    tight = under & ((near >= n0) | (away[near] < 9.0 * k)) & (near_d < 3.5)
    value = np.where(tight, np.minimum(value, 1.0 - smooth((to_neck - 1.2) / 1.8)), value)
    if bl.TRUNK in SKIN_KEPT:
        # (the trunk under cloth that keeps its place, the panels' upper part under the gathers and beside the sleeves: not drawn. Nobody sees under cloth that cannot lift, and with
        # the arms down the heavy body's chest came through it beside the sleeve; the 6 mm by which covered skin is drawn in were not enough: 27 patches in 40 frames, none with the
        # arms out as the blouse was draped. Lower down, where the cloth may swing, the skin is drawn in as before)
        # ("flank": in the Run and the bent Body ROM the heavy body's arm pressed the panel's side into the flank, 20 to 32 cm over the hem, under cloth that may move 2 to 10 cm and hung
        # up to 6 cm off: skin drawn in 4 mm came out up to 3.9 cm, 3 patches in 40 frames. That cloth is never lifted off the body, so the skin under it is not drawn either)
        within, fade, off = SKIN_KEPT[bl.TRUNK]
        if bl.TRUNK == "flank":
            # (the sides only, the outer half of the trunk's width at each height: an arm does not reach the front's and the back's middle, they keep the first try's 3.5 cm and stay
            # drawn for a hem that flies up)
            of_trunk = skin.arm < 0.35
            zi = np.clip(np.round(pos[:, 2]).astype(int), 0, 255)
            half_w = np.zeros(256)
            np.maximum.at(half_w, zi[of_trunk], np.abs(pos[of_trunk, 0]))
            half_w = np.maximum.reduce([np.roll(half_w, s) for s in (-2, -1, 0, 1, 2)])
            to_side = smooth((np.abs(pos[:, 0]) / np.maximum(half_w[zi], 1.0) - 0.45) / 0.2)
            # (and not within 20 cm of the hem: the hem may move 17.7 cm and a look under it must not find the skin gone; the heavy body's flank came through 23 to 31 cm over it)
            hem_at = float(P[g.ids["body"][-1]][:, 2].mean())
            within = SKIN_KEPT["hidden"][0] + (within - SKIN_KEPT["hidden"][0]) * to_side * smooth((pos[:, 2] - hem_at - 17.0 * k) / (3.0 * k))
        kept = under & (skin.arm < 0.35) & (near_d < off) & ~tight
        stays = smooth((limit_skin[near] - within * k) / (fade * k))
        value = np.where(kept, np.minimum(value, np.maximum(stays, 1.0 - smooth((to_neck - 1.2) / 1.8))), value)
    # (the trunk under the hanging body: the skin stays, a flying hem shows it, drawn in from a hand's breadth inside the hem up)
    hem_z = float(P[g.ids["body"][-1]][:, 2].mean())
    top_z = float(P[g.ids["body"][bl.RR][:bl.NF], 2].mean())
    hung = (skin.arm < 0.35) & (pos[:, 2] > hem_z) & (pos[:, 2] < top_z + 5.0) & ~tight
    value = np.where(hung, np.minimum(value, 1.0 - 0.72 * smooth((pos[:, 2] - hem_z - 3.0) / 10.0)), value)
    # (the upper arm in the sleeve: drawn in a little, down to over the elbow: a lifted arm shows it)
    for s in "lr":
        a = body.arms[s]
        d = bl.unit(a["elbow"] - a["shoulder"])
        t = (pos - a["shoulder"]) @ d
        inside = (a["share"] >= 0.35) & ~tight & (t < a["at"][1])
        if bl.SLEEVES == "tied":
            # (the arm in a tied sleeve: not drawn from the shoulder to 2 cm over the band, drawn in 3 mm under the band, whole from 1.5 cm inside the bell: the forearm one sees in it)
            line, at = a["line"], a["at"]
            on = np.array([p + np.clip(((pos - p) @ (e - p)) / ((e - p) @ (e - p)), 0, 1)[:, None] * (e - p) for p, e in zip(line[:-1], line[1:])])
            seg = np.linalg.norm(on - pos, axis=2).argmin(0)
            down = at[seg] + np.linalg.norm(on[seg, np.arange(len(pos))] - line[seg], axis=1)
            value = np.where(a["share"] >= 0.35, np.minimum(value, smooth((down - (g.measures[s]["band_at"] - 3.0 * k)) / (5.5 * k))), value)
            continue
        value = np.where(inside, np.minimum(value, 1.0 - 0.30 * smooth((a["at"][1] - 4.0 * k - t) / (8.0 * k))), value)
    value = np.where(value < 0.05, 0.0, value)
    _, one = np.unique(np.round(pos * 100).astype(np.int64), axis=0, return_inverse=True)
    most = np.zeros(one.max() + 1)
    np.maximum.at(most, one.ravel(), value)
    value = most[one.ravel()]
    # (for the textures: a tied sleeve's band, cm up from the hem on the sleeve's piece: its upper and its lower row)
    down = parts["r"].down
    band = np.array([down[-1] - down[bl.RR + g.band_row - 1], down[-1] - down[bl.RR + g.band_row]]) if bl.SLEEVES == "tied" else np.zeros(0)
    more = dict(ride=ride[0][src], ride_weight=ride[1][src], places=ride[2][src]) if ride else {}
    return dict(more, garment=bl.NAME, V=V, N=bl.unit(N), T=T, F=F, share=share[src], names=NAMES, W=W[src], S=SP[S], ST=ST, limit=sim_limit, sim_share=share[S], SW=W[S], skin=value,
                uv_cm=side, layout=layout, lines=np.array(lines), outer=outer, welded=welded, welded_p=P, band=band,
                arm_lines=np.array([[body.arms[s]["shoulder"], body.arms[s]["elbow"]] for s in "lr"]))


def drawn_from(P, S, sim_id, grids):
    """Per point five triples of particles and their weights, a cubic B-spline over the simulation's rows and columns (palazzo.py, smooth_near), and its place (grid, row, column): on
    one triangle of 4 by 5 cm alone the hem ran in straight lines from one particle to the next, and every fold of it was a corner. grids: ids [row][column] of the body and the
    sleeves, which rows are simulated, the simulated points [row][column], whether its triangles are turned. A point over the simulated rows, or on the yoke: weight -1 (the
    triangle nearest to it, which stands still)"""
    from palazzo import smooth_near
    near, weight, place = np.zeros((len(P), 5, 3), np.int64), np.full((len(P), 5), -1.0), np.full((len(P), 3), -1.0)
    for g, (ids, rows, q, flip) in enumerate(grids):
        at_row = np.interp(np.arange(len(ids)), rows, np.arange(len(rows)), left=-1.0)
        r, c = np.where((ids >= 0) & (at_row[:, None] >= 0.0) & (place[np.maximum(ids, 0), 0] < 0))
        grid = np.where(q >= 0, sim_id[np.maximum(q, 0)], -1)
        grid = np.concatenate([grid, grid[:, :1]], 1)
        at = np.stack([np.full(len(r), float(flip)), at_row[r], c / 3.0], 1)
        n, w = smooth_near(S, np.stack([grid, grid]), at)
        if g == 0:
            # (under the arms, down the side seams, the cloth is pulled to several times its length when they go up: there each vertex keeps to its own triangle, or it is torn off its neighbour)
            col, count = c / 3.0, len(ids[0]) / 3.0
            side = np.minimum.reduce([np.abs((col - m + 0.5 * count) % count - 0.5 * count) for m in ((bl.NF + 0.5 * bl.NU) / 3.0, (bl.NF + bl.NU + bl.NB + 0.5 * bl.NU) / 3.0)])
            some = np.maximum(smooth((side - 2.0) / 2.0), smooth((at_row[r] - 5.0) / 2.0))
            w[:, 1:] *= np.where(w[:, 0] >= 0, some, 1.0)[:, None]
            w[:, 0] = np.where(w[:, 0] >= 0, 1.0 - w[:, 1:].sum(1), w[:, 0])
        near[ids[r, c]], weight[ids[r, c]] = n, w
        place[ids[r, c]] = np.stack([np.full(len(r), float(g)), at_row[r], c / 3.0], 1)
    return near, weight, place


def ring_column(name):
    """The ring's column a half of the yoke starts at"""
    return bl.NF + bl.NS + bl.NB + bl.NS // 2 if name == "yoke_front" else bl.NF + bl.NS // 2
