"""Draw a cute kitten with matplotlib."""

import matplotlib.pyplot as plt
import numpy as np
from matplotlib.patches import Ellipse, PathPatch, Polygon
from matplotlib.path import Path

# Colour palette
BACKGROUND = "#FFF0F3"
OUTLINE = "#5B3A29"
FUR = "#F7B267"
STRIPE = "#E08A3C"
CREAM = "#FFF4E3"
PINK = "#FFAFBD"
NOSE = "#F2798F"
IRIS = "#6CC4A1"
PUPIL = "#2A1A14"
RED = "#E5484D"
GOLD = "#FFD23F"


def flip(side, points):
    """Mirror points horizontally when side is -1."""
    return [(side * x, y) for x, y in points]


def draw_kitten(ax):
    # ---------- drawing helpers ----------
    # Everything is a patch, so later shapes are painted over earlier ones.
    def oval(x, y, w, h, color, edge=OUTLINE, lw=3, **kwargs):
        return ax.add_patch(Ellipse((x, y), w, h, facecolor=color,
                                    edgecolor=edge, linewidth=lw, **kwargs))

    def shape(points, codes=None, color="none", edge=OUTLINE, lw=3, cap="round"):
        return ax.add_patch(PathPatch(Path(points, codes), facecolor=color,
                                      edgecolor=edge, linewidth=lw,
                                      capstyle=cap, joinstyle="round"))

    def curve(start, control, end, edge=OUTLINE, lw=2.5):
        shape([start, control, end], [Path.MOVETO, Path.CURVE3, Path.CURVE3],
              edge=edge, lw=lw)

    def blob(points, color, edge=OUTLINE, lw=3):
        """Closed, rounded shape: a start point, then (control, end) pairs."""
        codes = [Path.MOVETO] + [Path.CURVE3] * (len(points) - 1) + [Path.CLOSEPOLY]
        shape(points + [points[0]], codes, color, edge, lw)

    def heart(x, y, r):
        points = [(0, -1), (-1.6, 0.1), (-0.8, 1.2), (0, 0.4),
                  (0.8, 1.2), (1.6, 0.1), (0, -1), (0, -1)]
        codes = [Path.MOVETO] + [Path.CURVE4] * 6 + [Path.CLOSEPOLY]
        shape([(x + r * px, y + r * py) for px, py in points], codes, PINK, "none")

    # ---------- shadow and tail ----------
    oval(0.3, -4.8, 7, 0.7, "black", "none", alpha=0.07)

    t = np.linspace(0, 1, 100)[:, None]
    p0, p1, p2, p3 = np.array([(1.6, -4.1), (4.6, -5.0), (4.9, -2.4), (3.7, -1.5)])
    tail = ((1 - t)**3 * p0 + 3 * (1 - t)**2 * t * p1
            + 3 * (1 - t) * t**2 * p2 + t**3 * p3)
    shape(tail, edge=OUTLINE, lw=40)
    shape(tail, edge=FUR, lw=34)
    for i in (45, 65):
        shape(tail[i:i + 8], edge=STRIPE, lw=34, cap="butt")
    shape(tail[85:], edge=CREAM, lw=34)

    # ---------- body and paws ----------
    oval(0, -2.4, 4.2, 4.6, FUR)
    oval(0, -2.0, 2.2, 2.0, CREAM, "none")            # chest fluff

    for s in (-1, 1):
        oval(s * 1.7, -3.65, 1.7, 2.1, FUR)           # haunch
        oval(s * 2.0, -4.5, 1.3, 0.65, CREAM)         # back foot
        shape(flip(s, [(1.2, -3.0), (1.15, -4.45), (0.25, -4.45), (0.2, -3.0)]),
              color=FUR)                              # front leg
        oval(s * 0.7, -4.45, 1.15, 0.75, CREAM)       # front paw
        for dx in (-0.2, 0.2):                        # toes
            shape([(s * 0.7 + dx, -4.78), (s * 0.7 + dx, -4.52)], lw=2)

    # ---------- ears and head ----------
    for s in (-1, 1):
        blob(flip(s, [(2.9, 1.9), (3.1, 4.0), (2.75, 4.7), (2.6, 5.05),
                      (2.3, 4.8), (1.4, 4.2), (0.8, 3.6)]), FUR)
        blob(flip(s, [(2.35, 2.8), (2.75, 3.9), (2.62, 4.4), (2.52, 4.65),
                      (2.3, 4.45), (1.7, 4.05), (1.35, 3.6)]), PINK, "none")

    head = oval(0, 1.4, 6, 5, FUR, "none")

    # Tabby stripes, clipped so they stay inside the head
    stripes = [[(-0.22, 4), (0.22, 4), (0, 2.9)],
               [(-1.05, 4), (-0.6, 4), (-0.65, 3.1)],
               [(1.05, 4), (0.6, 4), (0.65, 3.1)]]
    for s in (-1, 1):
        stripes.append(flip(s, [(3.1, 1.85), (3.1, 1.55), (2.3, 1.55)]))
        stripes.append(flip(s, [(3.1, 1.25), (3.1, 0.95), (2.45, 1.0)]))
    for points in stripes:
        stripe = ax.add_patch(Polygon(points, facecolor=STRIPE, edgecolor="none"))
        stripe.set_clip_path(head)

    oval(0, 1.4, 6, 5, "none")                        # head outline

    # ---------- face ----------
    for s in (-1, 1):
        oval(s * 0.42, 0.3, 1.15, 0.9, CREAM, "none")            # muzzle
        oval(s * 2.1, 0.6, 0.85, 0.45, PINK, "none", alpha=0.8)  # blush

        x = s * 1.25
        oval(x, 1.45, 1.15, 1.35, IRIS)                          # eye
        oval(x, 1.45, 0.85, 1.1, PUPIL, "none")                  # pupil
        oval(x + 0.18, 1.75, 0.38, 0.42, "white", "none")        # big sparkle
        oval(x - 0.2, 1.15, 0.17, 0.17, "white", "none")         # small sparkle

    oval(0, 0.04, 0.34, 0.36, PINK, lw=2)                        # tiny tongue
    shape([(0, 0.5), (0, 0.27)], lw=2.5)
    for s in (-1, 1):
        curve((0, 0.27), (s * 0.22, -0.02), (s * 0.5, 0.24))     # mouth

    blob([(-0.22, 0.68), (0, 0.8), (0.22, 0.68), (0.12, 0.5),    # nose
          (0, 0.45), (-0.12, 0.5), (-0.22, 0.68)], NOSE, lw=2.5)

    for s in (-1, 1):                                            # whiskers
        for whisker in ([(0.95, 0.5), (2.2, 0.85), (3.6, 0.75)],
                        [(1.0, 0.3), (2.3, 0.4), (3.75, 0.15)],
                        [(0.95, 0.1), (2.2, -0.05), (3.5, -0.45)]):
            curve(*flip(s, whisker), lw=1.8)

    # ---------- collar and bell ----------
    collar = (-1.5, -0.75), (0, -1.85), (1.5, -0.75)
    curve(*collar, lw=17)
    curve(*collar, edge=RED, lw=12)
    oval(0, -1.65, 0.66, 0.66, GOLD)
    curve((-0.31, -1.6), (0, -1.74), (0.31, -1.6), lw=2)
    shape([(0, -1.8), (0, -1.96)], lw=2)
    oval(0, -1.8, 0.13, 0.13, OUTLINE, "none")

    # ---------- decorations ----------
    for x, y, r in [(-4.4, 3.3, 0.4), (4.4, 2.4, 0.32),
                    (4.1, 4.1, 0.22), (-4.7, 1.7, 0.2)]:
        heart(x, y, r)
    ax.text(0, 5.5, "Meow!", ha="center", va="center",
            fontsize=32, fontweight="bold", color=OUTLINE)


def main():
    fig, ax = plt.subplots(figsize=(8, 8), facecolor=BACKGROUND)
    fig.subplots_adjust(0, 0, 1, 1)
    ax.set(xlim=(-6, 6), ylim=(-5.7, 6.3), aspect="equal")
    ax.axis("off")

    draw_kitten(ax)

    fig.savefig("kitten.png", dpi=150)
    plt.show()


if __name__ == "__main__":
    main()
