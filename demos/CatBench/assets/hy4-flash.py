"""Draw a cute kitten using matplotlib.

Run:
    python cute_kitten.py

Requires: matplotlib (pip install matplotlib)
"""

import matplotlib
matplotlib.use("TkAgg")  # remove this line if you prefer another backend

import matplotlib.pyplot as plt
from matplotlib.patches import Circle, Ellipse, Polygon, Arc
import numpy as np


def draw_kitten(ax):
    ax.set_xlim(-6, 6)
    ax.set_ylim(-6, 6)
    ax.set_aspect("equal")
    ax.axis("off")

    fur = "#F6C98B"          # warm cream fur
    fur_shadow = "#E8B271"   # slightly darker fur for shading
    pink = "#F4A6B8"         # inner ears / nose / cheeks
    dark = "#3B2B25"         # eyes, whiskers, outlines
    white = "#FFFDF8"

    def patch(shape, **kwargs):
        ax.add_patch(shape)

    # ---- Tail (curvy, behind the body) ----
    t = np.linspace(0, 1, 200)
    tail_x = 2.4 + 2.6 * t
    tail_y = -3.2 + 1.8 * np.sin(np.pi * t) - 1.5 * t
    ax.plot(tail_x, tail_y, color=fur, lw=34, solid_capstyle="round", zorder=1)
    ax.plot(tail_x, tail_y, color=fur_shadow, lw=34, solid_capstyle="round",
            alpha=0.25, zorder=1)
    ax.plot(tail_x, tail_y, color=dark, lw=1.5, alpha=0.25, zorder=2)

    # ---- Body ----
    patch(Ellipse((0, -2.4), 5.4, 5.0, facecolor=fur, edgecolor=dark,
                  lw=2, zorder=3))

    # ---- Front paws ----
    for px in (-1.35, 1.35):
        patch(Ellipse((px, -4.5), 2.0, 1.3, facecolor=fur,
                      edgecolor=dark, lw=2, zorder=4))
        # tiny toe lines
        for dx in (-0.28, 0, 0.28):
            ax.plot([px + dx, px + dx], [-4.9, -4.35],
                    color=dark, lw=1, alpha=0.5, zorder=5)

    # ---- Head ----
    head = Circle((0, 1.1), 3.3, facecolor=fur, edgecolor=dark, lw=2, zorder=6)
    patch(head)

    # ---- Ears ----
    left_ear = Polygon([(-2.9, 3.0), (-2.2, 5.4), (-0.7, 3.6)],
                       closed=True, facecolor=fur, edgecolor=dark, lw=2, zorder=5)
    right_ear = Polygon([(2.9, 3.0), (2.2, 5.4), (0.7, 3.6)],
                        closed=True, facecolor=fur, edgecolor=dark, lw=2, zorder=5)
    patch(left_ear)
    patch(right_ear)
    # inner ears
    patch(Polygon([(-2.55, 3.25), (-2.15, 4.8), (-1.15, 3.5)],
                  closed=True, facecolor=pink, edgecolor="none", zorder=6))
    patch(Polygon([(2.55, 3.25), (2.15, 4.8), (1.15, 3.5)],
                  closed=True, facecolor=pink, edgecolor="none", zorder=6))

    # ---- Cheeks (fluffy) ----
    patch(Circle((-2.45, 0.2), 0.85, facecolor=white, edgecolor=dark,
                 lw=1.5, alpha=0.85, zorder=7))
    patch(Circle((2.45, 0.2), 0.85, facecolor=white, edgecolor=dark,
                 lw=1.5, alpha=0.85, zorder=7))

    # blush
    patch(Ellipse((-1.85, -0.05), 0.9, 0.5, facecolor=pink,
                  edgecolor="none", alpha=0.6, zorder=8))
    patch(Ellipse((1.85, -0.05), 0.9, 0.5, facecolor=pink,
                  edgecolor="none", alpha=0.6, zorder=8))

    # ---- Eyes (big and sparkly) ----
    for ex in (-1.15, 1.15):
        patch(Ellipse((ex, 1.35), 1.0, 1.35, facecolor=white,
                      edgecolor=dark, lw=1.5, zorder=9))
        patch(Ellipse((ex, 1.3), 0.62, 1.05, facecolor=dark,
                      edgecolor="none", zorder=10))
        patch(Circle((ex - 0.18, 1.65), 0.16, facecolor=white,
                     edgecolor="none", zorder=11))  # highlight
        patch(Circle((ex + 0.18, 1.0), 0.07, facecolor=white,
                     edgecolor="none", zorder=11))  # secondary sparkle

    # ---- Nose ----
    patch(Polygon([(-0.28, 0.15), (0.28, 0.15), (0, -0.12)],
                  closed=True, facecolor=pink, edgecolor=dark, lw=1.5, zorder=10))

    # ---- Mouth (two little smiles) ----
    ax.add_patch(Arc((-0.32, -0.12), 0.7, 0.6, angle=0,
                     theta1=200, theta2=350, color=dark, lw=1.8, zorder=10))
    ax.add_patch(Arc((0.32, -0.12), 0.7, 0.6, angle=0,
                     theta1=190, theta2=340, color=dark, lw=1.8, zorder=10))

    # ---- Whiskers ----
    for side in (-1, 1):
        for dy, length in ((0.25, 1.9), (0.0, 2.1), (-0.25, 1.9)):
            ax.plot([side * 0.4, side * (0.4 + length)],
                    [dy - 0.1, dy + 0.35 * np.sign(dy) if dy else dy],
                    color=dark, lw=1.4, alpha=0.8, zorder=10)

    # ---- Forehead stripes ----
    for sx in (-0.9, 0, 0.9):
        ax.plot([sx, sx], [3.6, 4.15], color=fur_shadow, lw=4,
                solid_capstyle="round", zorder=7)


def main():
    fig, ax = plt.subplots(figsize=(7, 7), facecolor="#FDF6EC")
    draw_kitten(ax)
    ax.set_facecolor("#FDF6EC")
    plt.title("A Cute Kitten", fontsize=18, color="#5A4638", pad=12)
    plt.tight_layout()
    plt.show()


if __name__ == "__main__":
    main()
