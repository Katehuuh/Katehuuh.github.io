"""Draw a cute kitten with matplotlib."""

import numpy as np
import matplotlib.pyplot as plt
from matplotlib.patches import Arc, Circle, Ellipse, FancyBboxPatch, Polygon

# ------------------------------------------------------------------ palette
BG = "#E4F4F6"        # background
SHADOW = "#C6E2E6"    # ground shadow
FUR = "#F8AC52"       # orange fur
FUR_DARK = "#E0873A"  # stripes
CREAM = "#FFF1D8"     # belly / paws / muzzle
PINK = "#FFA6B4"      # inner ears / blush
PINK_DEEP = "#FF6F91" # nose / bow tie
OUTLINE = "#5C3B2A"
EYE = "#3B2A22"


# ----------------------------------------------------------------- helpers
def bezier(p0, p1, p2, p3, n=200):
    """Sample a cubic Bezier curve -> (n, 2) array."""
    t = np.linspace(0, 1, n)[:, None]
    p0, p1, p2, p3 = (np.array(p, dtype=float) for p in (p0, p1, p2, p3))
    return ((1 - t) ** 3) * p0 + 3 * (1 - t) ** 2 * t * p1 \
        + 3 * (1 - t) * t ** 2 * p2 + t ** 3 * p3


def heart(ax, cx, cy, size, color, angle=0):
    """Draw a heart centred on (cx, cy); `size` is roughly its width."""
    t = np.linspace(0, 2 * np.pi, 200)
    x = 16 * np.sin(t) ** 3
    y = 13 * np.cos(t) - 5 * np.cos(2 * t) - 2 * np.cos(3 * t) - np.cos(4 * t)
    x, y = x / 32 * size, (y + 2.5) / 32 * size
    a = np.deg2rad(angle)
    xr = x * np.cos(a) - y * np.sin(a) + cx
    yr = x * np.sin(a) + y * np.cos(a) + cy
    ax.add_patch(Polygon(np.c_[xr, yr], closed=True, fc=color, ec="none", alpha=0.9))


# ------------------------------------------------------------------ canvas
fig, ax = plt.subplots(figsize=(7, 7), facecolor=BG)
fig.subplots_adjust(0, 0, 1, 1)
ax.set_facecolor(BG)
ax.set_xlim(0, 10)
ax.set_ylim(0, 10)
ax.set_aspect("equal")
ax.axis("off")

# Points per data unit, so the tail can be stroked with a data-unit width.
ppu = 72 * fig.get_size_inches()[0] * ax.get_position().width / 10

# ------------------------------------------------------------ ground shadow
ax.add_patch(Ellipse((5, 0.85), 7.6, 0.7, fc=SHADOW, ec="none", zorder=0.1))

# -------------------------------------------------------------------- tail
tail = bezier((6.4, 2.0), (8.6, 1.2), (9.6, 3.4), (8.3, 4.6))
ax.plot(tail[:, 0], tail[:, 1], color=OUTLINE, lw=0.82 * ppu,
        solid_capstyle="round", zorder=0.2)                       # outline
ax.plot(tail[:, 0], tail[:, 1], color=FUR, lw=0.72 * ppu,
        solid_capstyle="round", zorder=0.3)                       # fur
ax.plot(tail[150:, 0], tail[150:, 1], color=CREAM, lw=0.72 * ppu,
        solid_capstyle="round", zorder=0.4)                       # cream tip

# -------------------------------------------------------------------- body
ax.add_patch(Ellipse((5, 3.2), 4.4, 4.4, fc=FUR, ec=OUTLINE, lw=2.5))

# side stripes
for y in (3.9, 3.3):
    edge = 2.2 * np.sqrt(1 - ((y - 3.2) / 2.2) ** 2)
    for sgn in (-1, 1):
        x0 = 5 + sgn * (edge - 0.12)
        x1 = 5 + sgn * (edge - 0.55)
        ax.plot([x0, x1], [y, y - 0.05], color=FUR_DARK, lw=5,
                solid_capstyle="round")

# belly
ax.add_patch(Ellipse((5, 3.0), 2.2, 3.0, fc=CREAM, ec="none"))

# hind feet
for sgn in (-1, 1):
    x = 5 + sgn * 2.1
    ax.add_patch(Ellipse((x, 1.05), 1.5, 0.8, fc=FUR, ec=OUTLINE, lw=2.5))
    for dx in (0.2, 0.45):
        ax.plot([x + sgn * dx] * 2, [0.78, 1.0], color=OUTLINE, lw=1.5,
                solid_capstyle="round")

# front legs + paws
for x in (4.05, 5.95):
    ax.add_patch(FancyBboxPatch(
        (x - 0.5, 0.95), 1.0, 3.65,
        boxstyle="round,pad=0,rounding_size=0.45",
        fc=FUR, ec=OUTLINE, lw=2.5))
    ax.add_patch(Ellipse((x, 1.0), 1.2, 0.72, fc=CREAM, ec=OUTLINE, lw=2.5))
    for dx in (-0.2, 0.2):
        ax.plot([x + dx] * 2, [0.72, 0.92], color=OUTLINE, lw=1.5,
                solid_capstyle="round")

# -------------------------------------------------------------------- ears
ears = [((2.5, 7.5), (2.7, 9.7), (4.7, 8.5)),
        ((7.5, 7.5), (7.3, 9.7), (5.3, 8.5))]
for ear in ears:
    ax.add_patch(Polygon(ear, closed=True, fc=FUR, ec=OUTLINE, lw=2.5,
                         joinstyle="round"))
    cx = sum(p[0] for p in ear) / 3
    cy = sum(p[1] for p in ear) / 3
    inner = [(cx + 0.6 * (x - cx), cy + 0.6 * (y - cy)) for x, y in ear]
    ax.add_patch(Polygon(inner, closed=True, fc=PINK, ec="none"))

# -------------------------------------------------------------------- head
ax.add_patch(Ellipse((5, 6.5), 5.6, 4.4, fc=FUR, ec=OUTLINE, lw=2.5))

# forehead stripes
for (x0, y0), (x1, y1) in (((5.00, 8.50), (5.00, 7.85)),
                           ((4.42, 8.38), (4.52, 7.90)),
                           ((5.58, 8.38), (5.48, 7.90))):
    ax.plot([x0, x1], [y0, y1], color=FUR_DARK, lw=5.5,
            solid_capstyle="round")

# muzzle + blush
ax.add_patch(Ellipse((5, 5.75), 1.9, 1.25, fc=CREAM, ec="none"))
for x in (2.95, 7.05):
    ax.add_patch(Ellipse((x, 5.55), 0.85, 0.45, fc=PINK, ec="none", alpha=0.75))

# eyes
for x in (3.75, 6.25):
    ax.add_patch(Ellipse((x, 6.45), 0.78, 1.05, fc=EYE, ec="none"))
    ax.add_patch(Circle((x - 0.14, 6.68), 0.15, fc="white", ec="none"))
    ax.add_patch(Circle((x + 0.14, 6.22), 0.07, fc="white", ec="none"))

# nose + mouth
ax.add_patch(Polygon([(4.78, 6.02), (5.22, 6.02), (5.0, 5.82)], closed=True,
                     fc=PINK_DEEP, ec=OUTLINE, lw=1.5, joinstyle="round"))
for x in (4.75, 5.25):
    ax.add_patch(Arc((x, 5.82), 0.5, 0.42, theta1=180, theta2=360,
                     color=OUTLINE, lw=2))

# whiskers
for sgn in (-1, 1):
    ax.plot([5 + sgn * 1.9, 5 + sgn * 3.4], [5.95, 6.15],
            color=OUTLINE, lw=1.6, solid_capstyle="round")
    ax.plot([5 + sgn * 1.9, 5 + sgn * 3.4], [5.78, 5.60],
            color=OUTLINE, lw=1.6, solid_capstyle="round")

# ----------------------------------------------------------------- bow tie
for sgn in (-1, 1):
    ax.add_patch(Polygon([(5, 4.15), (5 + sgn * 0.7, 4.57),
                          (5 + sgn * 0.7, 3.73)],
                         closed=True, fc=PINK_DEEP, ec=OUTLINE, lw=2,
                         joinstyle="round"))
ax.add_patch(Circle((5, 4.15), 0.2, fc=PINK_DEEP, ec=OUTLINE, lw=2))

# --------------------------------------------------------- floating hearts
heart(ax, 1.45, 8.2, 0.9, PINK_DEEP, angle=15)
heart(ax, 8.75, 7.6, 0.6, PINK, angle=-12)
heart(ax, 8.2, 9.0, 0.4, "#FFD166", angle=10)

plt.savefig("kitten.png", dpi=150, facecolor=BG)
plt.show()
