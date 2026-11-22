import matplotlib.pyplot as plt
from matplotlib.patches import Ellipse, Circle, Polygon, PathPatch
from matplotlib.path import Path

# Palette
fur = "#F7C99B"
fur_dark = "#D9A06B"
outline = "#5B4033"
belly = "#FFE7D1"
pink = "#FF9FB2"
pink_soft = "#FFC2D1"
green = "#6BCB77"
bg = "#FFF7FB"

fig, ax = plt.subplots(figsize=(7, 7))
ax.set_xlim(-5, 5)
ax.set_ylim(-5, 5)
ax.set_aspect("equal")
ax.axis("off")
fig.patch.set_facecolor(bg)
ax.set_facecolor(bg)


def curve(points, color, lw, z):
    path = Path(points, [Path.MOVETO, Path.CURVE4, Path.CURVE4, Path.CURVE4])
    ax.add_patch(
        PathPatch(path, facecolor="none", edgecolor=color,
                  lw=lw, capstyle="round", zorder=z)
    )


# Soft ground shadow
ax.add_patch(Ellipse((0, -3.55), 6.2, 0.8, color="#EAD9E3", zorder=0))

# Tail curled behind body
curve([(1.55, -1.8), (4.3, -2.4), (4.4, 1.2), (2.6, 0.8)], outline, 18, 1)
curve([(1.55, -1.8), (4.3, -2.4), (4.4, 1.2), (2.6, 0.8)], fur, 13, 2)
ax.add_patch(Circle((2.55, 0.78), 0.34, facecolor=fur_dark, edgecolor="none", zorder=2.1))

# Body and belly
ax.add_patch(Ellipse((0, -1.7), 3.9, 3.1, facecolor=fur, edgecolor=outline, lw=2.2, zorder=3))
ax.add_patch(Ellipse((0, -1.85), 2.35, 1.9, facecolor=belly, edgecolor="none", zorder=3.1))

# Ears (behind head)
left_ear = Polygon([(-1.55, 2.25), (-2.35, 4.05), (-0.45, 2.95)],
                   closed=True, facecolor=fur, edgecolor=outline, lw=2.2, zorder=4)
right_ear = Polygon([(1.55, 2.25), (2.35, 4.05), (0.45, 2.95)],
                    closed=True, facecolor=fur, edgecolor=outline, lw=2.2, zorder=4)
ax.add_patch(left_ear)
ax.add_patch(right_ear)
ax.add_patch(Polygon([(-1.58, 2.62), (-2.02, 3.55), (-0.88, 2.96)],
                     closed=True, facecolor=pink_soft, edgecolor="none", zorder=4.1))
ax.add_patch(Polygon([(1.58, 2.62), (2.02, 3.55), (0.88, 2.96)],
                     closed=True, facecolor=pink_soft, edgecolor="none", zorder=4.1))

# Head
ax.add_patch(Ellipse((0, 1.0), 4.35, 3.65, facecolor=fur, edgecolor=outline, lw=2.2, zorder=5))

# Forehead tabby stripes
for x1, x2 in [(-0.75, -0.48), (0.0, 0.0), (0.75, 0.48)]:
    ax.plot([x1, x2], [2.35, 2.82], color=fur_dark, lw=3, solid_capstyle="round", zorder=5.2)

# Cheek blush
ax.add_patch(Ellipse((-1.62, 0.25), 0.62, 0.30, color=pink, alpha=0.45, zorder=5.2))
ax.add_patch(Ellipse((1.62, 0.25), 0.62, 0.30, color=pink, alpha=0.45, zorder=5.2))

# Eyes
for side in [-1, 1]:
    x = side * 1.02
    ax.add_patch(Ellipse((x, 1.28), 0.86, 1.05, facecolor="#2B2B2B", edgecolor="none", zorder=6))
    ax.add_patch(Ellipse((x, 1.24), 0.55, 0.76, facecolor=green, edgecolor="none", zorder=6.1))
    ax.add_patch(Ellipse((x, 1.22), 0.27, 0.45, facecolor="#111111", edgecolor="none", zorder=6.2))
    ax.add_patch(Circle((x - 0.12, 1.43), 0.11, facecolor="white", edgecolor="none", zorder=6.3))
    ax.add_patch(Circle((x + 0.11, 1.12), 0.05, facecolor="white", edgecolor="none", zorder=6.3))

# Nose
ax.add_patch(Polygon([(-0.28, 0.45), (0.28, 0.45), (0, 0.10)],
                     closed=True, facecolor=pink, edgecolor=outline, lw=1.6, zorder=7))

# Philtrum and smile
ax.plot([0, 0], [0.10, -0.18], color=outline, lw=2, zorder=7)
curve([(0, -0.18), (-0.25, -0.38), (-0.45, -0.38), (-0.72, -0.16)], outline, 2, 7)
curve([(0, -0.18), (0.25, -0.38), (0.45, -0.38), (0.72, -0.16)], outline, 2, 7)

# Whiskers
whiskers = [
    ((-1.15, 0.35), (-3.05, 0.78)),
    ((-1.20, 0.05), (-3.15, 0.05)),
    ((-1.15, -0.25), (-2.95, -0.68)),
    ((1.15, 0.35), (3.05, 0.78)),
    ((1.20, 0.05), (3.15, 0.05)),
    ((1.15, -0.25), (2.95, -0.68)),
]
for (x1, y1), (x2, y2) in whiskers:
    ax.plot([x1, x2], [y1, y2], color=outline, alpha=0.75, lw=1.8,
            solid_capstyle="round", zorder=7)

# Front paws
for side in [-1, 1]:
    x = side * 0.9
    ax.add_patch(Ellipse((x, -3.05), 1.1, 0.75, facecolor=fur,
                         edgecolor=outline, lw=2, zorder=8))
    for dx in [-0.22, 0, 0.22]:
        ax.plot([x + dx, x + dx], [-2.88, -3.22], color=outline, lw=1.6, zorder=8.1)

ax.set_title("A Cute Little Kitten", fontsize=16, color=outline, pad=10)

plt.tight_layout()
plt.show()
# plt.savefig("cute_kitten.png", dpi=200, bbox_inches="tight")
