"""The toggle that closes the hooded cape (cape.py): a turned piece of horn across the opening, on a cord from each side, each cord sewn under a leather tab.
Our own design, made of a few turned and drawn shapes; it moves as one piece with the neck of the cape."""
import numpy as np


def tube(path, radius, normals, around=8):
    """A tube's points, normals: path n x 3, radius n"""
    path, radius = np.asarray(path, float), np.broadcast_to(radius, (len(path),))
    t = np.gradient(path, axis=0)
    t /= np.maximum(np.linalg.norm(t, axis=1, keepdims=True), 1e-9)
    u = normals - t * np.einsum("ij,ij->i", normals, t)[:, None]
    u /= np.maximum(np.linalg.norm(u, axis=1, keepdims=True), 1e-9)
    v = np.cross(t, u)
    a = 2.0 * np.pi * np.arange(around + 1) / around
    n = np.cos(a)[None, :, None] * u[:, None] + np.sin(a)[None, :, None] * v[:, None]
    return path[:, None] + n * radius[:, None, None], n


def build(left, right, nl, nr, row, scale, corner, add, faces, src):
    """left, right: the two front edges (rows x 3), nl, nr their normals; row: the toggle's; corner: its place in the layout (cm). Adds vertices and faces"""
    def grid(P, Nn, uv, kind, flip=False):
        vid = np.array([[add(P[i, j], Nn[i, j], uv[i, j], src, kind) for j in range(P.shape[1])] for i in range(P.shape[0])])
        for i in range(P.shape[0] - 1):
            for j in range(P.shape[1] - 1):
                a, b, c, d = vid[i, j], vid[i, j + 1], vid[i + 1, j + 1], vid[i + 1, j]
                # (wound so that the face looks the way its normals do, as own_garments.vertex_normals has it)
                w = np.cross(P[i + 1, j] - P[i, j], P[i, j + 1] - P[i, j]) if np.linalg.norm(P[i, j + 1] - P[i, j]) > 1e-6 else np.cross(P[i + 1, j] - P[i, j], P[i + 1, j + 1] - P[i, j])
                m = Nn[i, j] + Nn[i + 1, j + 1]
                good = np.dot(w, m) > 0
                for tri in ((a, b, c), (a, c, d)):
                    faces.append(tri if good else tri[::-1])
        return vid
    middle = 0.5 * (left[row] + right[row])
    out = nl[row] + nr[row]
    out /= np.linalg.norm(out)
    across = left[row] - right[row]                                    # (to the wearer's left)
    across = across - out * np.dot(across, out)
    across = np.array([1.0, 0.0, 0.0]) - out * out[0] if np.linalg.norm(across) < 0.05 else across / np.linalg.norm(across)
    across /= np.linalg.norm(across)
    down = np.cross(across, out)
    down = down if down[2] < 0 else -down
    lift = 1.2
    # ---- the horn: a barrel, 5 cm long, a waist where the cord goes round
    x = np.concatenate([[-2.5, -2.5], 2.5 * np.sin(np.linspace(-np.pi / 2, np.pi / 2, 15))[1:-1], [2.5, 2.5]])
    r = 0.62 * np.sqrt(np.clip(1.0 - (np.abs(x) / 2.65) ** 3.0, 0, 1)) + 0.03
    r *= 1.0 - 0.22 * np.exp(-(x / 0.42) ** 2)
    r[0] = r[-1] = 0.0
    a = 2.0 * np.pi * np.arange(13) / 12
    ring = np.cos(a)[:, None] * out + np.sin(a)[:, None] * down
    P = middle + out * lift + x[:, None, None] * across + r[:, None, None] * ring[None]
    slope = np.gradient(r, np.arange(len(r))) / np.maximum(np.gradient(x, np.arange(len(x))), 0.05)
    Nn = ring[None] - np.clip(slope, -3, 3)[:, None, None] * across
    Nn[0], Nn[-1] = -across, across
    Nn /= np.linalg.norm(Nn, axis=2, keepdims=True)
    uv = np.stack(np.meshgrid(x + 2.5, a * 0.5, indexing="ij"), -1) + corner
    grid(P, Nn, uv, "horn")
    # ---- each side: a leather tab, rounded, sewn on the front; two strands of cord from under it to the horn's waist
    for side, edge, n_edge in ((1.0, left, nl), (-1.0, right, nr)):
        long, half = 3.0, 1.05
        u = np.linspace(0.0, 1.0, 9)
        wide = half * np.sqrt(np.clip(1.0 - np.maximum((u - 0.55) / 0.45, 0.0) ** 2.2, 0.0, 1)) * (0.86 + 0.14 * u)
        wide[-1] = 0.12
        k = np.linspace(-1.0, 1.0, 7)
        base = edge[row] + side * across * 1.25
        n = out
        P = base + (side * long * u)[:, None, None] * across + (wide[:, None] * k[None])[..., None] * down
        # (it lies on the front, which falls away from the middle: bent with the chest)
        P = P - (0.028 * (long * u) ** 2)[:, None, None] * n
        top = P + n * 0.32
        uv = np.stack(np.meshgrid(u * long, k * half + half, indexing="ij"), -1) + corner + np.array([0.0, 4.0])
        grid(top, np.broadcast_to(n, P.shape), uv, "tab")
        # (its cut edge, all round)
        rim = [(0, j) for j in range(7)] + [(i, 6) for i in range(1, 9)] + [(8, j) for j in range(5, -1, -1)] + [(i, 0) for i in range(7, -1, -1)]
        c = P.mean((0, 1))
        a0 = np.stack([top[i, j] for i, j in rim])
        a1 = a0 - n * 0.42
        side_n = a0 - c
        side_n -= n * (side_n @ n)[:, None]
        side_n /= np.maximum(np.linalg.norm(side_n, axis=1, keepdims=True), 1e-9)
        uv = np.stack([np.stack([uv[i, j] for i, j in rim])] * 2)
        grid(np.stack([a0, a1]), np.stack([side_n, side_n]), uv, "tab")
        for s in (-1.0, 1.0):
            t = np.linspace(0.0, 1.0, 8)
            p0 = base + side * across * 0.7 + down * 0.42 * s + out * 0.30
            p1 = middle + side * across * 0.10 + down * 0.40 * s + out * (lift + 0.12)
            path = p0 + (p1 - p0) * t[:, None] + out * (0.35 * np.sin(np.pi * t))[:, None]
            Q, Nq = tube(path, 0.15, np.broadcast_to(out, path.shape))
            uv = np.stack(np.meshgrid(t * 2.6, np.linspace(0, 0.95, Q.shape[1]), indexing="ij"), -1) + corner + np.array([5.0, 4.0 + 1.2 * (s > 0)])
            grid(Q, Nq, uv, "cord")
    # (the loop round the horn's waist)
    t = np.linspace(0.0, 2.0 * np.pi, 17)
    path = middle + out * lift + (np.cos(t)[:, None] * out + np.sin(t)[:, None] * down) * 0.60
    Q, Nq = tube(path, 0.15, path - middle - out * lift)
    uv = np.stack(np.meshgrid(t * 0.5, np.linspace(0, 0.95, Q.shape[1]), indexing="ij"), -1) + corner + np.array([5.0, 7.0])
    grid(Q, Nq, uv, "cord")
