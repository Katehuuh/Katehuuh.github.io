"""
kitten.py — a cute cartoon kitten drawn with matplotlib.

    python kitten.py      # shows the drawing and saves kitten.png
"""

from math import comb

import numpy as np
import matplotlib.pyplot as plt
from matplotlib.patches import Circle, Ellipse, Polygon

# ---------------------------------------------------------------- palette
FUR     = "#F7C583"   # ginger coat
STRIPE  = "#E3A159"   # tabby stripes
CREAM   = "#FFF4E3"   # muzzle, belly, paws
PINK    = "#F79BB6"   # inner ears, blush, hearts
NOSE    = "#E8798F"
INK     = "#4A3728"   # eyes, mouth, whiskers
OUTLINE = "#C9884A"
BG      = "#FDF4E8"
LW      = 2.2         # outline thickness
CX      = 5.0         # line of symmetry


# ---------------------------------------------------------------- helpers
def bezier(points, n=120):
    """Sample a Bézier curve of any degree through the given control points."""
    P = np.asarray(points, float)
    t = np.linspace(0.0, 1.0, n)[:, None]
    k = len(P) - 1
    curve = np.zeros((n, 2))
    for i, p in enumerate(P):
        curve += comb(k, i) * t**i * (1 - t)**(k - i) * p
    return curve


def join(*segments):
    """Glue curve segments together (dropping duplicated join points)."""
    return np.vstack([segments[0]] + [s[1:] for s in segments[1:]])


def mirror(pts, x0=CX):
    """Reflect a point list left <-> right, so features only get drawn once."""
    pts = np.asarray(pts, float).copy()
    pts[:, 0] = 2 * x0 - pts[:, 0]
    return pts


def poly(ax, pts, **kw):
    p = Polygon(pts, closed=True, **kw)
    ax.add_patch(p)
    return p


def stroke(ax, pts, color=INK, lw=2.0, z=6, alpha=1.0, clip=None):
    c = bezier(pts)
    line, = ax.plot(c[:, 0], c[:, 1], color=color, lw=lw, alpha=alpha,
                    solid_capstyle="round", zorder=z)
    if clip is not None:
        line.set_clip_path(clip)
    return line


def tapered(center, widths, **kw):
    """Turn a centreline + width profile into a filled, round-tipped shape."""
    d = np.gradient(center, axis=0)
    d /= np.linalg.norm(d, axis=1)[:, None]
    normal = np.column_stack([-d[:, 1], d[:, 0]])
    left = center + normal * widths[:, None]
    right = center - normal * widths[:, None]
    return Polygon(np.vstack([left, right[::-1]]), closed=True, **kw)


def heart(cx, cy, s=0.02):
    t = np.linspace(0, 2 * np.pi, 200)
    x = 16 * np.sin(t) ** 3
    y = 13 * np.cos(t) - 5 * np.cos(2 * t) - 2 * np.cos(3 * t) - np.cos(4 * t)
    return np.column_stack([cx + s * x, cy + s * y])


# ---------------------------------------------------------------- drawing
def draw_kitten(ax):
    # ---- soft shadow on the ground
    ax.add_patch(Ellipse((CX, 0.75), 5.4, 0.55, facecolor=INK, alpha=0.07, zorder=0))

    # ---- tail (behind the body)
    tc = bezier([(6.1, 1.5), (8.7, 0.9), (9.5, 3.3), (8.05, 4.55)], 220)
    t = np.linspace(0, 1, len(tc))
    w = 0.44 - 0.24 * t                                   # thick base -> thin tip
    tip = t > 0.9
    w[tip] *= np.sqrt(np.clip(1 - ((t[tip] - 0.9) / 0.1) ** 2, 0, 1))
    tail = tapered(tc, w, facecolor=FUR, edgecolor=OUTLINE, lw=LW, zorder=1)
    ax.add_patch(tail)
    for f in (0.22, 0.42, 0.62, 0.80):                    # tail rings
        i = int(f * (len(tc) - 1))
        d = tc[min(i + 1, len(tc) - 1)] - tc[max(i - 1, 0)]
        d /= np.linalg.norm(d)
        n = np.array([-d[1], d[0]]) * 0.6
        a, b = tc[i] + n, tc[i] - n
        ring, = ax.plot([a[0], b[0]], [a[1], b[1]], color=STRIPE, lw=7,
                        solid_capstyle="round", zorder=1.5)
        ring.set_clip_path(tail)

    # ---- body
    body = Ellipse((CX, 2.9), 3.8, 4.2, facecolor=FUR, edgecolor="none", zorder=2)
    ax.add_patch(body)
    ax.add_patch(Ellipse((CX, 2.75), 2.4, 3.0, facecolor=CREAM, zorder=2.1))
    for pts in ([(3.00, 3.90), (3.60, 3.70), (3.95, 3.35)],
                [(2.95, 3.20), (3.60, 3.00), (3.90, 2.65)],
                [(3.05, 2.50), (3.65, 2.30), (3.90, 1.95)]):
        stroke(ax, pts, STRIPE, 7, z=2.2, clip=body)
        stroke(ax, mirror(pts), STRIPE, 7, z=2.2, clip=body)
    ax.add_patch(Ellipse((CX, 2.9), 3.8, 4.2, facecolor="none",
                         edgecolor=OUTLINE, lw=LW, zorder=2.3))

    # ---- front paws
    for cx in (CX - 0.85, CX + 0.85):
        ax.add_patch(Ellipse((cx, 1.15), 1.3, 0.85, facecolor=CREAM,
                             edgecolor=OUTLINE, lw=LW, zorder=3))
        for dx in (-0.2, 0.2):
            stroke(ax, [(cx + dx, 1.40), (cx + dx * 1.05, 1.10)],
                   OUTLINE, 1.6, z=3.1)

    # ---- ears (drawn first, the head covers their base)
    ear = join(bezier([(3.45, 7.15), (2.98, 8.50), (3.32, 9.40)]),
               bezier([(3.32, 9.40), (4.20, 8.90), (4.85, 7.80)]),
               bezier([(4.85, 7.80), (4.15, 7.30), (3.45, 7.15)]))
    inner = join(bezier([(3.78, 7.60), (3.50, 8.50), (3.62, 8.95)]),
                 bezier([(3.62, 8.95), (4.15, 8.55), (4.50, 7.85)]),
                 bezier([(4.50, 7.85), (4.10, 7.60), (3.78, 7.60)]))
    for pts, ins in ((ear, inner), (mirror(ear), mirror(inner))):
        poly(ax, pts, facecolor=FUR, edgecolor=OUTLINE, lw=LW, zorder=4)
        poly(ax, ins, facecolor=PINK, alpha=0.85, zorder=4.1)

    # ---- head
    head = Ellipse((CX, 6.3), 4.2, 3.8, facecolor=FUR, edgecolor="none", zorder=5)
    ax.add_patch(head)
    for pts in ([(5.00, 8.45), (5.00, 8.00), (5.00, 7.55)],          # forehead
                [(4.50, 8.30), (4.42, 7.90), (4.50, 7.50)],
                [(2.85, 7.00), (3.30, 6.95), (3.60, 6.80)],          # cheeks
                [(2.80, 6.50), (3.25, 6.45), (3.55, 6.35)]):
        stroke(ax, pts, STRIPE, 7.5, z=5.2, clip=head)
        if pts[0][0] != CX:
            stroke(ax, mirror(pts), STRIPE, 7.5, z=5.2, clip=head)
    ax.add_patch(Ellipse((CX, 6.3), 4.2, 3.8, facecolor="none",
                         edgecolor=OUTLINE, lw=LW, zorder=5.3))

    # ---- muzzle + blush
    ax.add_patch(Ellipse((CX, 5.62), 1.9, 1.15, facecolor=CREAM, zorder=5.5))
    for cx in (CX - 1.28, CX + 1.28):
        ax.add_patch(Ellipse((cx, 5.90), 0.85, 0.45, facecolor=PINK,
                             alpha=0.5, zorder=5.6))

    # ---- big sparkly eyes
    for cx in (CX - 0.8, CX + 0.8):
        s = -1 if cx < CX else 1
        ax.add_patch(Ellipse((cx, 6.60), 0.80, 1.05, facecolor=INK, zorder=6))
        ax.add_patch(Circle((cx - 0.15 * s, 6.85), 0.15, facecolor="white", zorder=6.1))
        ax.add_patch(Circle((cx + 0.16 * s, 6.35), 0.075, facecolor="white",
                            alpha=0.9, zorder=6.1))

    # ---- little nose
    nose = join(bezier([(4.79, 5.97), (5.00, 6.03), (5.21, 5.97)]),
                bezier([(5.21, 5.97), (5.16, 5.80), (5.00, 5.66)]),
                bezier([(5.00, 5.66), (4.84, 5.80), (4.79, 5.97)]))
    poly(ax, nose, facecolor=NOSE, zorder=6.2)

    # ---- "ω" mouth
    stroke(ax, [(5.0, 5.66), (5.0, 5.50)], INK, 2.0, z=6.2)
    mouth = [(5.0, 5.50), (4.83, 5.27), (4.62, 5.45)]
    stroke(ax, mouth, INK, 2.0, z=6.2)
    stroke(ax, mirror(mouth), INK, 2.0, z=6.2)

    # ---- whiskers
    for pts in ([(4.20, 5.95), (3.30, 6.15), (2.35, 6.25)],
                [(4.15, 5.70), (3.30, 5.70), (2.30, 5.60)],
                [(4.20, 5.45), (3.40, 5.25), (2.50, 4.95)]):
        stroke(ax, pts, INK, 1.6, z=6.5, alpha=0.75)
        stroke(ax, mirror(pts), INK, 1.6, z=6.5, alpha=0.75)

    # ---- a little love in the air
    for cx, cy, s in ((1.95, 8.30, 0.020), (8.60, 8.60, 0.027), (8.95, 5.60, 0.015)):
        poly(ax, heart(cx, cy, s), facecolor=PINK, alpha=0.7, zorder=8)
    ax.text(7.55, 7.55, "meow~", fontsize=15, color=NOSE, style="italic",
            rotation=12, zorder=8)


def main():
    fig, ax = plt.subplots(figsize=(7, 7), dpi=110)
    fig.patch.set_facecolor(BG)
    ax.set_facecolor(BG)
    ax.set(xlim=(0.6, 10.0), ylim=(0.2, 10.0), aspect="equal")
    ax.axis("off")

    draw_kitten(ax)

    fig.savefig("kitten.png", dpi=200, facecolor=fig.get_facecolor(),
                bbox_inches="tight")
    plt.show()


if __name__ == "__main__":
    main()
