import matplotlib.pyplot as plt
from matplotlib.patches import Circle, Ellipse, Polygon, Arc

# Colors
ORANGE = "#FFB86B"
DARK_ORANGE = "#E8893A"
CREAM = "#FFF3E0"
PINK = "#FF9AA2"
GREEN = "#4CAF50"
BACKGROUND = "#FFF8F0"

fig, ax = plt.subplots(figsize=(8, 8))
fig.patch.set_facecolor(BACKGROUND)
ax.set_facecolor(BACKGROUND)
ax.set_xlim(0, 10)
ax.set_ylim(0, 10)
ax.set_aspect("equal")
ax.axis("off")

# Ground
ax.add_patch(Ellipse((5, 1.5), 7, 1.2, facecolor="#E8F5E9", edgecolor="none", zorder=0))

# Tail (thick rounded line with outline)
ax.plot([6.8, 8.6, 9.0, 8.4], [2.8, 2.2, 4.0, 5.8],
        color=DARK_ORANGE, linewidth=20, solid_capstyle="round", zorder=1)
ax.plot([6.8, 8.6, 9.0, 8.4], [2.8, 2.2, 4.0, 5.8],
        color=ORANGE, linewidth=14, solid_capstyle="round", zorder=2)

# Body
ax.add_patch(Ellipse((5, 3.5), 4.2, 3.4, facecolor=ORANGE,
                     edgecolor=DARK_ORANGE, linewidth=3, zorder=3))
# Belly
ax.add_patch(Ellipse((5, 3.2), 2.4, 2.2, facecolor=CREAM, edgecolor="none", zorder=4))

# Ears
ax.add_patch(Polygon([[3.0, 7.8], [3.9, 9.7], [5.0, 8.3]], closed=True,
                     facecolor=ORANGE, edgecolor=DARK_ORANGE, linewidth=3, zorder=5))
ax.add_patch(Polygon([[7.0, 7.8], [6.1, 9.7], [5.0, 8.3]], closed=True,
                     facecolor=ORANGE, edgecolor=DARK_ORANGE, linewidth=3, zorder=5))

# Inner ears
ax.add_patch(Polygon([[3.5, 8.0], [4.0, 9.2], [4.7, 8.3]], closed=True,
                     facecolor=PINK, edgecolor="none", zorder=6))
ax.add_patch(Polygon([[6.5, 8.0], [6.0, 9.2], [5.3, 8.3]], closed=True,
                     facecolor=PINK, edgecolor="none", zorder=6))

# Head
ax.add_patch(Circle((5, 6.8), 2.2, facecolor=ORANGE,
                    edgecolor=DARK_ORANGE, linewidth=3, zorder=7))

# Muzzle
ax.add_patch(Ellipse((5, 6.0), 1.8, 1.2, facecolor=CREAM, edgecolor="none", zorder=8))

# Forehead stripes
for x in [4.6, 5.0, 5.4]:
    ax.plot([x, x], [8.4, 8.85], color=DARK_ORANGE, linewidth=3,
            solid_capstyle="round", zorder=9)

# Blush
for x in [3.5, 6.5]:
    ax.add_patch(Circle((x, 6.2), 0.35, facecolor=PINK, alpha=0.6,
                        edgecolor="none", zorder=9))

# Eyes
for x in [4.2, 5.8]:
    ax.add_patch(Circle((x, 7.0), 0.38, facecolor="white",
                        edgecolor=DARK_ORANGE, linewidth=2, zorder=10))
    ax.add_patch(Circle((x, 7.0), 0.28, facecolor=GREEN, edgecolor="none", zorder=11))
    ax.add_patch(Circle((x, 7.0), 0.15, facecolor="black", edgecolor="none", zorder=12))
    ax.add_patch(Circle((x + 0.08, 7.08), 0.07, facecolor="white",
                        edgecolor="none", zorder=13))

# Nose
ax.add_patch(Polygon([[5, 6.35], [4.75, 6.1], [5.25, 6.1]], closed=True,
                     facecolor=PINK, edgecolor=DARK_ORANGE, linewidth=2, zorder=14))

# Mouth - cute "w"
ax.add_patch(Arc((4.8, 6.1), 0.5, 0.35, theta1=200, theta2=340,
                 edgecolor=DARK_ORANGE, linewidth=2, zorder=14))
ax.add_patch(Arc((5.2, 6.1), 0.5, 0.35, theta1=200, theta2=340,
                 edgecolor=DARK_ORANGE, linewidth=2, zorder=14))

# Whiskers
for xs, ys in [([4.4, 2.7], [6.2, 6.4]), ([4.4, 2.7], [6.0, 5.9]), ([4.4, 2.7], [5.8, 5.4])]:
    ax.plot(xs, ys, color=DARK_ORANGE, linewidth=1.5, alpha=0.7, zorder=15)
for xs, ys in [([5.6, 7.3], [6.2, 6.4]), ([5.6, 7.3], [6.0, 5.9]), ([5.6, 7.3], [5.8, 5.4])]:
    ax.plot(xs, ys, color=DARK_ORANGE, linewidth=1.5, alpha=0.7, zorder=15)

# Paws
for x in [3.9, 6.1]:
    ax.add_patch(Ellipse((x, 1.9), 1.2, 0.7, facecolor=ORANGE,
                         edgecolor=DARK_ORANGE, linewidth=2, zorder=9))
    ax.plot([x - 0.15, x - 0.15], [1.8, 2.0], color=DARK_ORANGE, linewidth=1.5, zorder=10)
    ax.plot([x + 0.15, x + 0.15], [1.8, 2.0], color=DARK_ORANGE, linewidth=1.5, zorder=10)

plt.tight_layout()
# plt.savefig("kitten.png", dpi=300, bbox_inches="tight")  # uncomment to save
plt.show()
