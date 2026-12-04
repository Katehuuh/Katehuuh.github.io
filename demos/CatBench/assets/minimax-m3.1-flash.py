#!/usr/bin/env python3
"""
cute_kitten.py
==============
Draw a cute kitten using nothing but matplotlib patches.

    pip install matplotlib numpy
    python cute_kitten.py        # saves cute_kitten.png and shows it
"""

import numpy as np
import matplotlib.pyplot as plt
from matplotlib.patches import Arc, Circle, Ellipse, Polygon
from matplotlib.transforms import Affine2D

# ----------------------------------------------------------------- colours
FUR       = "#F6C26F"   # golden fur
FUR_DARK  = "#E0A44E"   # stripes / shading
FUR_LIGHT = "#FFE1B0"   # belly, paws, inner ear
EAR_PINK  = "#F79FB2"
NOSE      = "#E4748F"
BLUSH     = "#FF9DB1"
EYE       = "#2C2836"
INK       = "#6A4A3B"   # mouth
WHISKER   = "#8A6552"
BG        = "#FFF8F2"
HALO      = "#FFEDD6"
SPARKLE   = "#FFD79B"


# ----------------------------------------------------------------- helpers
def q_curve(p0, p1, p2, n=24):
    """Points along a quadratic Bezier curve."""
    t = np.linspace(0.0, 1.0, n)
    x = (1 - t) ** 2 * p0[0] + 2 * (1 - t) * t * p1[0] + t ** 2 * p2[0]
    y = (1 - t) ** 2 * p0[1] + 2 * (1 - t) * t * p1[1] + t ** 2 * p2[1]
    return np.column_stack((x, y))


def c_curve_pt(p0, p1, p2, p3, t):
    """Point on a cubic Bezier at parameter t."""
    mt = 1.0 - t
    return (
        mt ** 3 * p0[0] + 3 * mt ** 2 * t * p1[0] + 3 * mt * t ** 2 * p2[0] + t ** 3 * p3[0],
        mt ** 3 * p0[1] + 3 * mt ** 2 * t * p1[1] + 3 * mt * t ** 2 * p2[1] + t ** 3 * p3[1],
    )


def c_tangent(p0, p1, p2, p3, t):
    """Unit tangent of a cubic Bezier at parameter t."""
    mt = 1.0 - t
    dx = 3 * mt ** 2 * (p1[0] - p0[0]) + 6 * mt * t * (p2[0] - p1[0]) + 3 * t ** 2 * (p3[0] - p2[0])
    dy = 3 * mt ** 2 * (p1[1] - p0[1]) + 6 * mt * t * (p2[1] - p1[1]) + 3 * t ** 2 * (p3[1] - p2[1])
    n = np.hypot(dx, dy) or 1.0
    return dx / n, dy / n


def head_transform(ax, cx, cy, deg):
    """Rotate about the head's own centre, then move it into place."""
    a = np.deg2rad(deg)
    rot = np.array([[np.cos(a), -np.sin(a), 0.0],
                    [np.sin(a),  np.cos(a), 0.0],
                    [0.0,        0.0,       1.0]])
    move = np.array([[1.0, 0.0, cx],
                     [0.0, 1.0, cy],
                     [0.0, 0.0, 1.0]])
    return Affine2D(move @ rot) + ax.transData


def sparkle(ax, x, y, size, color=SPARKLE, alpha=0.95, zorder=6):
    """A little four-pointed star."""
    pts = []
    for i in range(8):
        ang = np.pi / 2 * (i / 2) + np.pi / 2
        r = size if i % 2 == 0 else size * 0.28
        pts.append((x + r * np.cos(ang), y + r * np.sin(ang)))
    ax.add_patch(Polygon(pts, closed=True, facecolor=color,
                         edgecolor="none", alpha=alpha, zorder=zorder))


def mirror(points):
    """Mirror a list of (x, y) points across the y-axis."""
    return [(-x, y) for x, y in points]


# ------------------------------------------------------------ the kitten
def draw_kitten(ax, tilt=-7.0):
    # ---------------------------------------------------------- backdrop
    ax.add_patch(Circle((0, 0.1), 4.1, facecolor=HALO, edgecolor="none", zorder=0))
    ax.add_patch(Ellipse((0, -3.40), 3.6, 0.62, facecolor="#E7CFB4",
                         alpha=0.55, edgecolor="none", zorder=1))

    # -------------------------------------------------------------- tail
    tail = ((1.15, -2.60), (2.95, -3.25), (3.45, -0.60), (2.90, 0.70))

    def tail_width(t):
        return 0.10 + 0.46 * (1.0 - t) ** 0.85      # tapered towards the tip

    left, right = [], []
    for t in np.linspace(0, 1, 80):
        x, y = c_curve_pt(*tail, t)
        dx, dy = c_tangent(*tail, t)
        nx, ny = -dy, dx
        w = tail_width(t)
        left.append((x + nx * w, y + ny * w))
        right.append((x - nx * w, y - ny * w))
    ax.add_patch(Polygon(left + right[::-1], closed=True, facecolor=FUR,
                         edgecolor="none", zorder=2))

    for tc in (0.30, 0.55, 0.78):                  # tail stripes
        bl, br = [], []
        for t in np.linspace(tc - 0.055, tc + 0.055, 10):
            x, y = c_curve_pt(*tail, t)
            dx, dy = c_tangent(*tail, t)
            nx, ny = -dy, dx
            w = tail_width(t) * 1.03
            bl.append((x + nx * w, y + ny * w))
            br.append((x - nx * w, y - ny * w))
        ax.add_patch(Polygon(bl + br[::-1], closed=True, facecolor=FUR_DARK,
                             edgecolor="none", zorder=3))

    ax.add_patch(Circle(tail[3], 0.13, facecolor=FUR, edgecolor="none", zorder=4))

    # -------------------------------------------------------------- body
    ax.add_patch(Ellipse((0, -1.90), 2.90, 3.00, facecolor=FUR,
                         edgecolor="none", zorder=4))
    ax.add_patch(Ellipse((0, -2.05), 1.70, 1.90, facecolor=FUR_LIGHT,
                         edgecolor="none", zorder=5))

    stripes = [((-1.05, -0.85), (-1.28, -1.08), (-1.00, -1.38)),
               ((-1.35, -1.45), (-1.50, -1.70), (-1.15, -2.05)),
               ((-1.28, -2.25), (-1.42, -2.50), (-1.05, -2.80))]
    for a, b, c in stripes:
        for pts in (q_curve(a, b, c), q_curve(*mirror([a, b, c]))):
            ax.plot(pts[:, 0], pts[:, 1], color=FUR_DARK, lw=6,
                    solid_capstyle="round", zorder=6)

    # little front paws
    for sx in (-0.72, 0.72):
        ax.add_patch(Ellipse((sx, -3.22), 0.98, 0.64, facecolor=FUR_LIGHT,
                             edgecolor="none", zorder=6))
        for dx in (-0.18, 0.18):
            ax.plot([sx + dx, sx + dx], [-3.48, -3.22], color=FUR_DARK,
                    lw=2, alpha=0.6, zorder=7)

    # -------------------------------------------------------------- head
    tf = head_transform(ax, 0.0, 1.55, tilt)

    def hp(patch):                       # add a patch in head coordinates
        patch.set_transform(tf)
        ax.add_patch(patch)
        return patch

    hp(Ellipse((0, 0), 4.00, 3.40, facecolor=FUR, edgecolor="none", zorder=10))

    ear_outer = [(-2.02, 0.70), (-1.72, 2.28), (-0.85, 1.32)]
    ear_inner = [(-1.86, 0.92), (-1.68, 1.98), (-1.08, 1.30)]
    hp(Polygon(ear_outer, closed=True, facecolor=FUR, edgecolor="none", zorder=11))
    hp(Polygon(mirror(ear_outer), closed=True, facecolor=FUR,
               edgecolor="none", zorder=11))
    hp(Polygon(ear_inner, closed=True, facecolor=EAR_PINK,
               edgecolor="none", zorder=12))
    hp(Polygon(mirror(ear_inner), closed=True, facecolor=EAR_PINK,
               edgecolor="none", zorder=12))

    # forehead stripes
    brows = [((0.00, 1.60), (0.00, 1.42), (0.00, 1.18)),
             ((-0.55, 1.50), (-0.50, 1.32), (-0.42, 1.10))]
    for a, b, c in brows:
        for pts in (q_curve(a, b, c), q_curve(*mirror([a, b, c]))):
            ax.plot(pts[:, 0], pts[:, 1], color=FUR_DARK, lw=6,
                    solid_capstyle="round", transform=tf, zorder=13)

    # blush
    for sx in (-1.45, 1.45):
        hp(Ellipse((sx, -0.55), 0.85, 0.50, facecolor=BLUSH, alpha=0.60,
                   edgecolor="none", zorder=13))

    # eyes + sparkly highlights
    for ex in (-0.82, 0.82):
        hp(Ellipse((ex, 0.12), 0.88, 1.05, facecolor=EYE,
                   edgecolor="none", zorder=14))
        hp(Circle((ex - 0.16, 0.32), 0.16, facecolor="white",
                  edgecolor="none", zorder=15))
        hp(Circle((ex + 0.17, -0.14), 0.075, facecolor="white", alpha=0.85,
                  edgecolor="none", zorder=15))

    # nose
    hp(Polygon([(-0.20, -0.30), (0.20, -0.30), (0.00, -0.56)],
               closed=True, facecolor=NOSE, edgecolor="none", zorder=14))
    hp(Circle((-0.07, -0.36), 0.05, facecolor="white", alpha=0.5,
              edgecolor="none", zorder=15))

    # little "w" mouth
    ax.plot([0, 0], [-0.54, -0.70], color=INK, lw=2, transform=tf, zorder=14)
    for mx in (-0.26, 0.26):
        hp(Arc((mx, -0.70), 0.52, 0.38, theta1=180, theta2=360,
               edgecolor=INK, lw=2, zorder=14))

    # whiskers
    whiskers = [((-1.35, 0.20), (-2.70, 0.55)),
                ((-1.45, -0.05), (-2.85, -0.05)),
                ((-1.35, -0.30), (-2.60, -0.62))]
    for (x0, y0), (x1, y1) in whiskers:
        for (a, b) in (((x0, y0), (x1, y1)), tuple(mirror([(x0, y0), (x1, y1)]))):
            ax.plot([a[0], b[0]], [a[1], b[1]], color=WHISKER, lw=1.4,
                    solid_capstyle="round", transform=tf, zorder=16)

    # ------------------------------------------------------- sparkles & text
    for (x, y, s) in [(-3.0, 2.5, 0.34), (3.3, 2.0, 0.28),
                      (-2.6, -2.2, 0.24), (2.9, -2.3, 0.30)]:
        sparkle(ax, x, y, s)

    ax.text(0, -3.92, "meow!", ha="center", va="center", fontsize=18,
            color="#C8A07C", fontstyle="italic", zorder=7)


def main():
    fig, ax = plt.subplots(figsize=(8, 8), dpi=110)
    fig.patch.set_facecolor(BG)
    ax.set_facecolor(BG)

    draw_kitten(ax)

    ax.set_xlim(-4.2, 4.2)
    ax.set_ylim(-4.2, 4.2)
    ax.set_aspect("equal")
    ax.axis("off")

    fig.savefig("cute_kitten.png", dpi=200, facecolor=BG, bbox_inches="tight")
    plt.show()


if __name__ == "__main__":
    main()
