"""The blouse's cloth simulation (blouse.py): a pattern is laid round the body as a plain shell, then every edge grows from the shell's length to the length it was cut to,
under gravity. What is wider than the body has room for buckles into gathers and folds. Position based, small steps:

  edges      a stretched one is pulled back fully, a pressed one mostly gives way (cloth does not take pressure, it folds)
  bends      three points in a row want to lie on a line, over one, two and four cells: no fold narrower than the cloth can make, round folds
  the body   a distance field (trunk and arms), with friction
  itself     two points never come nearer than the cloth is thick, unless they are neighbours in the shell"""
import numpy as np
from numba import njit


@njit(cache=True)
def _sample(field, origin, h, x, y, z):
    nx, ny, nz = field.shape
    gx, gy, gz = (x - origin[0]) / h, (y - origin[1]) / h, (z - origin[2]) / h
    i, j, k = int(gx), int(gy), int(gz)
    if gx < 1 or gy < 1 or gz < 1 or i > nx - 3 or j > ny - 3 or k > nz - 3:
        return 99.0, 0.0, 0.0, 1.0
    fx, fy, fz = gx - i, gy - j, gz - k
    v = a = b = c = 0.0
    for cx in range(2):
        wx = fx if cx else 1 - fx
        for cy in range(2):
            wy = fy if cy else 1 - fy
            for cz in range(2):
                wz = fz if cz else 1 - fz
                f = field[i + cx, j + cy, k + cz]
                v += f * wx * wy * wz
                a += f * (1 if cx else -1) * wy * wz
                b += f * (1 if cy else -1) * wx * wz
                c += f * (1 if cz else -1) * wx * wy
    return v, a, b, c


@njit(cache=True)
def _pairs(p, shell, reach, limit, share, out_a, out_b, out_d):
    """Every pair of points nearer than reach whose distance in the shell allows the contact, with the distance they keep"""
    n = len(p)
    lo0, lo1, lo2 = p[:, 0].min(), p[:, 1].min(), p[:, 2].min()
    nx = int((p[:, 0].max() - lo0) / reach) + 1
    ny = int((p[:, 1].max() - lo1) / reach) + 1
    nz = int((p[:, 2].max() - lo2) / reach) + 1
    cell = np.empty(n, np.int64)
    head = np.full(nx * ny * nz, -1, np.int64)
    link = np.empty(n, np.int64)
    for i in range(n):
        c = (int((p[i, 0] - lo0) / reach) * ny + int((p[i, 1] - lo1) / reach)) * nz + int((p[i, 2] - lo2) / reach)
        cell[i] = c
        link[i] = head[c]
        head[c] = i
    count = 0
    for i in range(n):
        ci = cell[i]
        cz = ci % nz
        cy = (ci // nz) % ny
        cx = ci // (nz * ny)
        for x in range(max(cx - 1, 0), min(cx + 2, nx)):
            for y in range(max(cy - 1, 0), min(cy + 2, ny)):
                for z in range(max(cz - 1, 0), min(cz + 2, nz)):
                    j = head[(x * ny + y) * nz + z]
                    while j >= 0:
                        if j > i:
                            d2 = (p[i, 0] - p[j, 0]) ** 2 + (p[i, 1] - p[j, 1]) ** 2 + (p[i, 2] - p[j, 2]) ** 2
                            if d2 < reach * reach:
                                s = np.sqrt((shell[i, 0] - shell[j, 0]) ** 2 + (shell[i, 1] - shell[j, 1]) ** 2 + (shell[i, 2] - shell[j, 2]) ** 2)
                                keep = min(limit, share * s)
                                if keep > 0.30 and count < len(out_a):
                                    out_a[count] = i
                                    out_b[count] = j
                                    out_d[count] = keep
                                    count += 1
                        j = link[j]
    return count


@njit(cache=True)
def _run(p, q, inv, ia, ib, start, cut, stiff, ta, tb, tc, bend, field, origin, h, shell, steps, grow, iters, gravity, thickness, friction, damping, contact, every, pull):
    room = 60 * len(p)
    ca, cb, cd = np.empty(room, np.int64), np.empty(room, np.int64), np.empty(room)
    contacts = 0
    for step in range(steps):
        g = 1.0 if grow <= 0 else min((step + 1.0) / grow, 1.0)
        g = g * g * (3 - 2 * g)
        if contact > 0 and step % every == 0:
            contacts = _pairs(p, shell, contact + 0.35, contact, 0.8, ca, cb, cd)
        for i in range(len(p)):
            if inv[i] > 0:
                m = 0.0
                for c in range(3):
                    v = (p[i, c] - q[i, c]) * damping
                    m += v * v
                    q[i, c] = p[i, c]
                    p[i, c] += v
                p[i, 0] += gravity * pull[i, 0]; p[i, 1] += gravity * pull[i, 1]; p[i, 2] += gravity * pull[i, 2]
        for it in range(iters):
            for k in range(len(ia)):
                a, b = ia[k], ib[k]
                w = inv[a] + inv[b]
                if w == 0:
                    continue
                rest = start[k] + (cut[k] - start[k]) * g
                dx, dy, dz = p[b, 0] - p[a, 0], p[b, 1] - p[a, 1], p[b, 2] - p[a, 2]
                d = np.sqrt(dx * dx + dy * dy + dz * dz)
                if d < 1e-9:
                    continue
                s = stiff[k]
                if d < rest:
                    s *= 0.4
                f = s * (d - rest) / (d * w)
                p[a, 0] += inv[a] * f * dx; p[a, 1] += inv[a] * f * dy; p[a, 2] += inv[a] * f * dz
                p[b, 0] -= inv[b] * f * dx; p[b, 1] -= inv[b] * f * dy; p[b, 2] -= inv[b] * f * dz
            for k in range(len(ta)):
                a, b, c = ta[k], tb[k], tc[k]
                w = inv[a] + 4 * inv[b] + inv[c]
                if w == 0:
                    continue
                f = bend[k] * 2.0 / w
                for x in range(3):
                    e = (0.5 * (p[a, x] + p[c, x]) - p[b, x]) * f
                    p[b, x] += 2 * inv[b] * e
                    p[a, x] -= inv[a] * e
                    p[c, x] -= inv[c] * e
            for k in range(contacts):
                a, b = ca[k], cb[k]
                w = inv[a] + inv[b]
                if w == 0:
                    continue
                dx, dy, dz = p[b, 0] - p[a, 0], p[b, 1] - p[a, 1], p[b, 2] - p[a, 2]
                d = np.sqrt(dx * dx + dy * dy + dz * dz)
                if d >= cd[k] or d < 1e-9:
                    continue
                f = 0.8 * (d - cd[k]) / (d * w)
                p[a, 0] += inv[a] * f * dx; p[a, 1] += inv[a] * f * dy; p[a, 2] += inv[a] * f * dz
                p[b, 0] -= inv[b] * f * dx; p[b, 1] -= inv[b] * f * dy; p[b, 2] -= inv[b] * f * dz
            for i in range(len(p)):
                if inv[i] == 0:
                    continue
                v, a, b, c = _sample(field, origin, h, p[i, 0], p[i, 1], p[i, 2])
                if v < thickness:
                    s = np.sqrt(a * a + b * b + c * c)
                    if s < 1e-6:
                        continue
                    a /= s; b /= s; c /= s
                    out = min(thickness - v, 0.5)
                    p[i, 0] += out * a; p[i, 1] += out * b; p[i, 2] += out * c
                    m0, m1, m2 = p[i, 0] - q[i, 0], p[i, 1] - q[i, 1], p[i, 2] - q[i, 2]
                    along = m0 * a + m1 * b + m2 * c
                    p[i, 0] -= friction * (m0 - along * a)
                    p[i, 1] -= friction * (m1 - along * b)
                    p[i, 2] -= friction * (m2 - along * c)
    return contacts


def simulate(p, held, links, bends, field, phases, thickness=0.6, contact=0.75, friction=0.25, seed=5, pull=None):
    """links: a, b, the shell's length, the cut's length, stiffness; bends: a, b (the middle), c, stiffness; field: (values, origin, cell).
    phases: dicts of steps, grow (the steps over which the lengths go from the shell's to the cut's; 0: cut from the start), iters, gravity, damping.
    pull: per point the direction it falls in (unit vectors; none: straight down). A part that the game carries on a turned joint is draped with the plumb line as that joint sees it"""
    p, shell = p.astype(np.float64).copy(), p.astype(np.float64).copy()
    inv = np.where(held, 0.0, 1.0)
    rng = np.random.default_rng(seed)
    i, j = rng.permutation(len(links[0])), rng.permutation(len(bends[0]))
    ia, ib, start, cut, stiff = (np.ascontiguousarray(np.asarray(x)[i]) for x in links)
    ta, tb, tc, bend = (np.ascontiguousarray(np.asarray(x)[j]) for x in bends)
    values, origin, h = field
    pull = np.ascontiguousarray(np.tile([0.0, 0.0, -1.0], (len(p), 1)) if pull is None else np.asarray(pull, np.float64))
    for f in phases:
        q = p.copy()
        _run(p, q, inv, ia.astype(np.int64), ib.astype(np.int64), start.astype(np.float64), cut.astype(np.float64), stiff.astype(np.float64), ta.astype(np.int64), tb.astype(np.int64),
             tc.astype(np.int64), bend.astype(np.float64), values, np.asarray(origin, np.float64), float(h), shell, int(f["steps"]), int(f.get("grow", 0)), int(f["iters"]),
             float(f["gravity"]), thickness, friction, float(f["damping"]), float(f.get("contact", contact)), 8, pull)
    return p
