"""Draw a cute kitten with matplotlib.

Usage:
    python kitten.py               # show the kitten in a window
    python kitten.py kitten.png    # save it to an image file instead
"""

import sys

import matplotlib.pyplot as plt
import numpy as np
from matplotlib.patches import Ellipse, PathPatch
from matplotlib.path import Path

BACKGROUND = "#dff3f5"
SHADOW = "#bcdde2"
HEART = "#ffb3c6"
FUR = "#f9b872"
STRIPE = "#e08e45"
CREAM = "#fff4e3"
OUTLINE = "#5b3a2e"
PINK = "#ff9fb0"
NOSE = "#f0718a"
EYE_DARK = "#2f2230"
IRIS = "#5bbf9f"
BOW = "#e8566f"
GOLD = "#ffd166"


def bezier(start, *segments, side=1, closed=False):
    """Build a smooth path.

    Each segment is a list of 1, 2 or 3 points: a straight line, a quadratic
    curve or a cubic curve. side=-1 mirrors the path left to right.
    """
    code_for = {1: Path.LINETO, 2: Path.CURVE3, 3: Path.CURVE4}
    points, codes = [start], [Path.MOVETO]
    for segment in segments:
        points += segment
        codes += [code_for[len(segment)]] * len(segment)
    if closed:
        points.append(start)
        codes.append(Path.CLOSEPOLY)
    return Path([(side * x, y) for x, y in points], codes)


def tail_edges():
    """Return the two edges of an S-shaped tail with a rounded tip."""
    p0, p1, p2, p3 = np.array([(1.0, -3.7), (4.6, -4.8), (3.0, -1.9), (4.1, -1.2)])
    t = np.linspace(0, 1, 200)[:, None]
    center = ((1 - t) ** 3 * p0 + 3 * (1 - t) ** 2 * t * p1
              + 3 * (1 - t) * t ** 2 * p2 + t ** 3 * p3)
    tangent = np.gradient(center, axis=0)
    tangent /= np.linalg.norm(tangent, axis=1, keepdims=True)
    normal = tangent[:, ::-1] * [-1, 1]
    half_width = 0.34 * np.sqrt(1 - np.clip((t - 0.88) / 0.12, 0, 1) ** 2)
    return center + normal * half_width, center - normal * half_width


def draw_kitten(ax):
    """Draw the kitten. Shapes stack in the order they are added."""

    def oval(x, y, width, height, color, angle=0, outline=False, alpha=1):
        ax.add_patch(Ellipse(
            (x, y), width, height, angle=angle, facecolor=color, alpha=alpha,
            edgecolor=OUTLINE if outline else "none", linewidth=2.5))

    def fill(path, color, outline=False):
        ax.add_patch(PathPatch(
            path, facecolor=color, edgecolor=OUTLINE if outline else "none",
            linewidth=2.5, joinstyle="round"))

    def stroke(path, width):
        ax.add_patch(PathPatch(
            path, facecolor="none", edgecolor=OUTLINE,
            linewidth=width, capstyle="round"))

    # Floor shadow and floating hearts
    oval(0.4, -4.65, 7.2, 0.8, SHADOW)
    t = np.linspace(0, 2 * np.pi, 100)
    heart = np.column_stack([
        16 * np.sin(t) ** 3,
        13 * np.cos(t) - 5 * np.cos(2 * t) - 2 * np.cos(3 * t) - np.cos(4 * t),
    ]) / 16
    for x, y, size in ((-3.7, 3.7, 0.40), (-4.2, 2.3, 0.25), (3.5, 4.1, 0.28),
                       (4.0, 2.8, 0.45), (-3.6, -1.6, 0.32)):
        fill(Path(heart * size + (x, y)), HEART)

    # Tail with stripes and a cream tip
    left, right = tail_edges()
    tail = Path(np.vstack([left, right[::-1]]))
    fill(tail, FUR)
    for start, stop, color in ((95, 107, STRIPE), (118, 130, STRIPE),
                               (141, 153, STRIPE), (166, 200, CREAM)):
        band = np.vstack([left[start:stop], right[start:stop][::-1]])
        fill(Path(band), color)
    stroke(tail, 2.5)

    # Body and tummy
    oval(0, -2.3, 4.0, 4.3, FUR, outline=True)
    oval(0, -2.6, 2.5, 3.1, CREAM)

    for side in (-1, 1):
        # Flank stripes
        oval(side * 1.65, -2.75, 0.50, 0.16, STRIPE, angle=side * 10)
        oval(side * 1.55, -3.10, 0.45, 0.16, STRIPE, angle=side * 10)

        # Arm, paw and toe lines
        oval(side * 1.25, -1.75, 0.90, 1.90, FUR, angle=-side * 25, outline=True)
        oval(side * 0.93, -2.40, 0.85, 0.72, CREAM, angle=-side * 25, outline=True)
        for dx in (-0.12, 0.12):
            x = side * 0.93 + dx
            stroke(bezier((x, -2.70), [(x, -2.52)]), 2)

        # Foot with toe beans
        foot = side * 1.45
        oval(foot, -4.0, 1.50, 1.45, CREAM, outline=True)
        oval(foot, -4.17, 0.66, 0.50, PINK)
        for dx, dy in ((-0.45, 0.13), (-0.17, 0.38), (0.17, 0.38), (0.45, 0.13)):
            oval(foot + dx, -4.0 + dy, 0.24, 0.28, PINK)

    # Ears, then the head on top of them
    for side in (-1, 1):
        fill(bezier((2.3, 2.0), [(2.65, 3.6), (2.25, 4.4)],
                    [(2.12, 4.6), (1.92, 4.45)], [(1.1, 4.0), (0.5, 3.2)],
                    side=side, closed=True), FUR, outline=True)
        fill(bezier((2.1, 2.6), [(2.35, 3.5), (2.1, 3.98)],
                    [(2.02, 4.1), (1.88, 4.0)], [(1.35, 3.65), (0.95, 3.1)],
                    side=side, closed=True), PINK)
    oval(0, 1.4, 5.0, 4.1, FUR, outline=True)
    oval(0, 2.95, 0.22, 0.80, STRIPE)

    for side in (-1, 1):
        # Forehead and cheek stripes, blush, muzzle
        oval(side * 0.48, 2.92, 0.20, 0.60, STRIPE, angle=-side * 12)
        oval(side * 2.10, 1.80, 0.58, 0.16, STRIPE, angle=side * 8)
        oval(side * 2.12, 1.38, 0.55, 0.16, STRIPE)
        oval(side * 1.72, 0.42, 0.75, 0.42, PINK, alpha=0.55)
        oval(side * 0.36, 0.32, 0.95, 0.72, CREAM)

        # Big sparkly eye
        eye = side * 1.05
        oval(eye, 1.25, 1.10, 1.30, EYE_DARK)
        oval(eye, 1.25, 0.92, 1.12, IRIS)
        oval(eye, 1.30, 0.70, 0.92, EYE_DARK)
        oval(eye - 0.16, 1.55, 0.36, 0.42, "white")
        oval(eye + 0.18, 0.95, 0.18, 0.20, "white")

        # Whiskers
        for y0, y1 in ((0.72, 1.05), (0.50, 0.50), (0.28, -0.05)):
            stroke(bezier((1.6, y0), [(2.4, y0 + 0.12), (3.3, y1)], side=side), 1.8)

        # Half of the smile
        stroke(bezier((0, 0.48), [(0, 0.35)],
                      [(0.03, 0.08), (0.42, 0.05), (0.5, 0.28)], side=side), 2.5)

    # Nose
    fill(bezier((-0.22, 0.74), [(0, 0.86), (0.22, 0.74)],
                [(0.24, 0.6), (0, 0.48)], [(-0.24, 0.6), (-0.22, 0.74)],
                closed=True), NOSE, outline=True)

    # Bow with a little bell
    for side in (-1, 1):
        fill(bezier((0, -0.92), [(0.3, -0.5), (0.85, -0.4), (0.95, -0.62)],
                    [(1.0, -0.8), (1.0, -1.05), (0.95, -1.22)],
                    [(0.85, -1.44), (0.3, -1.34), (0, -0.92)],
                    side=side, closed=True), BOW, outline=True)
    oval(0, -0.95, 0.5, 0.5, GOLD, outline=True)
    oval(0, -1.0, 0.1, 0.1, OUTLINE)
    stroke(bezier((0, -1.02), [(0, -1.15)]), 2)


def main():
    fig, ax = plt.subplots(figsize=(7, 7.35), facecolor=BACKGROUND)
    fig.subplots_adjust(left=0, bottom=0, right=1, top=1)
    draw_kitten(ax)
    ax.set(xlim=(-5, 5), ylim=(-5.4, 5.1), aspect="equal")
    ax.axis("off")

    if len(sys.argv) > 1:
        fig.savefig(sys.argv[1], dpi=200, facecolor=BACKGROUND)
        print(f"Saved {sys.argv[1]}")
    else:
        plt.show()


if __name__ == "__main__":
    main()
