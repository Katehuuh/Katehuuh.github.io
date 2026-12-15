"""Draw a cute kitten with matplotlib.

Run:  python kitten.py
Saves: cute_kitten.png  (and opens an interactive window if a GUI backend is available)
"""

import numpy as np
import matplotlib.pyplot as plt
from matplotlib.patches import Arc, Circle, Ellipse, Polygon

# ---------------------------------------------------------------- palette
FUR = "#F7B267"        # main coat
FUR_DARK = "#E08E45"   # stripes / shading
FUR_LIGHT = "#FFE7C4"  # belly
OUTLINE = "#B4713C"    # body outlines
LINE = "#8A5228"       # whiskers, mouth
PINK = "#FFA8B5"       # inner ears, blush
NOSE = "#F26D8E"       # nose
EYE = "#33261C"        # eyes
BG = "#FFF8EE"         # canvas
HALO = "#FFEDD8"       # circle behind the kitten


# ---------------------------------------------------------------- helpers
def bezier(p0, p1, p2, n=64):
    """Quadratic bezier through control points p0 -> p1 -> p2."""
    t = np.linspace(0.0, 1.0, n)[:, None]
    p0, p1, p2 = (np.asarray(p, dtype=float) for p in (p0, p1, p2))
    return (1 - t) ** 2 * p0 + 2 * (1 - t) * t * p1 + t ** 2 * p2


def stroke(ax, pts, color, lw, zorder, alpha=1.0):
    """Draw a smooth round-capped stroke through a list of points."""
    ax.plot(pts[:, 0], pts[:, 1], color=color, lw=lw, alpha=alpha,
            solid_capstyle="round", solid_joinstyle="round", zorder=zorder)


def ear(ax, x0, y0, x1, y1, x2, y2, flip=False):
    """One ear: outer triangle plus the pink inner ear."""
    tri = Polygon([(x0, y0), (x1, y1), (x2, y2)],
                  closed=True, facecolor=FUR, edgecolor=OUTLINE,
                  lw=3, joinstyle="round", zorder=2)
    ax.add_patch(tri)

    # inner ear, shrunk toward the tip
    base = np.array([(x0, y0), (x1, y1), (x2, y2)], dtype=float)
    centroid = base.mean(axis=0)
    inner = centroid + (base - centroid) * 0.62
    inner[2] = centroid + (inner[2] - centroid) * 0.95  # keep the tip a bit longer
    ax.add_patch(Polygon(inner, closed=True, facecolor=PINK,
                         edgecolor="none", zorder=2.1))


def eye(ax, x, y=0.42):
    """A big glossy eye with two highlights."""
    ax.add_patch(Ellipse((x, y), 0.58, 0.70, facecolor=EYE,
                         edgecolor=OUTLINE, lw=2.0, zorder=4))
    ax.add_patch(Circle((x - 0.10, y + 0.14), 0.125, facecolor="white",
                        edgecolor="none", zorder=4.1))
    ax.add_patch(Circle((x + 0.11, y - 0.13), 0.060, facecolor="white",
                        alpha=0.9, edgecolor="none", zorder=4.1))


def whiskers(ax, side):
    """Three whiskers on one side of the face (side = -1 left, +1 right).

    Drawn below the head and the tail (zorder 0.9) so they emerge from the
    cheeks and pass behind the tail instead of ending on top of it.
    """
    starts = [(1.00, 0.06), (1.05, -0.12), (1.00, -0.30)]
    controls = [(1.65, 0.24), (1.72, -0.10), (1.62, -0.46)]
    ends = [(2.30, 0.20), (2.38, -0.16), (2.24, -0.62)]
    for s, c, e in zip(starts, controls, ends):
        pts = bezier((side * s[0], s[1]),
                     (side * c[0], c[1]),
                     (side * e[0], e[1]))
        stroke(ax, pts, LINE, lw=2.2, zorder=0.9, alpha=0.85)


def draw_kitten(ax):
    # ---- backdrop -----------------------------------------------------
    ax.add_patch(Circle((0, 0), 2.42, facecolor=HALO, edgecolor="none", zorder=0))
    ax.add_patch(Ellipse((0, -2.02), 3.1, 0.34, facecolor="#000000",
                         alpha=0.06, edgecolor="none", zorder=0.5))

    # ---- tail ---------------------------------------------------------
    tail = bezier((0.95, -1.55), (2.45, -1.45), (1.95, -0.10))
    stroke(ax, tail, OUTLINE, lw=37, zorder=1)
    stroke(ax, tail, FUR, lw=31, zorder=1.1)

    # tail stripes
    for frac, w in ((0.62, 0.20), (0.86, 0.15)):
        i = int(frac * (len(tail) - 1))
        p = tail[i]
        d = tail[min(i + 1, len(tail) - 1)] - tail[max(i - 1, 0)]
        d = d / (np.linalg.norm(d) + 1e-9)
        n = np.array([-d[1], d[0]])
        ax.plot([p[0] - n[0] * w, p[0] + n[0] * w],
                [p[1] - n[1] * w, p[1] + n[1] * w],
                color=FUR_DARK, lw=9, solid_capstyle="round", zorder=1.2)

    # ---- ears (behind the head) ---------------------------------------
    ear(ax, -1.28, 1.10, -0.92, 2.18, -0.28, 1.68)
    ear(ax, 1.28, 1.10, 0.92, 2.18, 0.28, 1.68)

    # ---- body ---------------------------------------------------------
    ax.add_patch(Ellipse((0, -1.15), 2.25, 1.65, facecolor=FUR,
                         edgecolor=OUTLINE, lw=3, zorder=2.5))
    ax.add_patch(Ellipse((0, -1.20), 1.30, 1.10, facecolor=FUR_LIGHT,
                         edgecolor="none", zorder=2.6))

    # ---- paws ---------------------------------------------------------
    for x in (-0.74, 0.74):
        ax.add_patch(Ellipse((x, -1.74), 0.86, 0.60, facecolor=FUR,
                             edgecolor=OUTLINE, lw=3, zorder=2.7))
        for t in (-0.16, 0.16):
            ax.plot([x + t, x + t], [-2.00, -1.80],
                    color=OUTLINE, lw=2.2, solid_capstyle="round", zorder=2.75)

    # ---- head ---------------------------------------------------------
    ax.add_patch(Ellipse((0, 0.50), 2.90, 2.60, facecolor=FUR,
                         edgecolor=OUTLINE, lw=3.2, zorder=3))

    # forehead stripes
    for x, top, depth in ((-0.55, 1.64, 0.28), (0.0, 1.76, 0.36), (0.55, 1.64, 0.28)):
        ax.add_patch(Polygon([(x - 0.10, top), (x + 0.10, top), (x, top - depth)],
                             closed=True, facecolor=FUR_DARK, edgecolor="none",
                             joinstyle="round", zorder=3.1))

    # ---- face ---------------------------------------------------------
    eye(ax, -0.56)
    eye(ax, 0.56)

    # blush
    for x in (-0.95, 0.95):
        ax.add_patch(Ellipse((x, -0.14), 0.56, 0.32, facecolor=PINK,
                             alpha=0.55, edgecolor="none", zorder=3.5))

    # nose: rounded downward triangle
    ax.add_patch(Polygon([(-0.17, 0.12), (0.17, 0.12), (0.0, -0.03)],
                         closed=True, facecolor=NOSE, edgecolor="none",
                         joinstyle="round", zorder=5))

    # mouth: philtrum + two small "u" arcs
    ax.plot([0, 0], [0.0, -0.16], color=LINE, lw=2.6,
            solid_capstyle="round", zorder=5)
    for x in (-0.24, 0.24):
        ax.add_patch(Arc((x, -0.16), 0.50, 0.40, theta1=180, theta2=360,
                         color=LINE, lw=2.6, zorder=5))

    whiskers(ax, -1)
    whiskers(ax, 1)


def make_ax():
    fig, ax = plt.subplots(figsize=(7, 7), dpi=140)
    fig.patch.set_facecolor(BG)
    ax.set_facecolor(BG)
    ax.set_xlim(-2.6, 2.6)
    ax.set_ylim(-2.6, 2.6)
    ax.set_aspect("equal")
    ax.axis("off")
    return fig, ax


def main():
    fig, ax = make_ax()
    draw_kitten(ax)
    fig.subplots_adjust(left=0.01, right=0.99, bottom=0.01, top=0.99)
    fig.savefig("cute_kitten.png", facecolor=fig.get_facecolor())
    if "agg" not in plt.get_backend().lower():  # skip on headless backends
        plt.show()


if __name__ == "__main__":
    main()
