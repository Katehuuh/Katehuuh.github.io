import matplotlib.pyplot as plt
from matplotlib.path import Path
from matplotlib.patches import Arc, Circle, Ellipse, PathPatch, Polygon

# Colors
FUR = "#F2B880"
CREAM = "#FFF0D2"
OUTLINE = "#6B4F3A"
DARK = "#3B302C"
PINK = "#F49AA2"
STRIPE = "#D98E52"
BACKGROUND = "#FFF9F2"

fig, ax = plt.subplots(figsize=(6, 6))
fig.patch.set_facecolor(BACKGROUND)
ax.set_facecolor(BACKGROUND)

ax.set_xlim(-3.2, 4.4)
ax.set_ylim(-3.7, 4.4)
ax.set_aspect("equal")
ax.axis("off")

# Ground shadow
ax.add_patch(
    Ellipse((0, -3.12), 4.4, 0.45,
            facecolor="#E9DCCF", edgecolor="none", alpha=0.7, zorder=0)
)

# Curved tail, drawn twice to create an outline
tail = Path(
    [(1.1, -2.0), (3.7, -3.4), (4.4, 0.8), (2.85, 0.25)],
    [Path.MOVETO, Path.CURVE4, Path.CURVE4, Path.CURVE4]
)

for color, width, z in ((OUTLINE, 25, 1), (FUR, 20, 1.1)):
    ax.add_patch(
        PathPatch(tail, facecolor="none", edgecolor=color,
                  lw=width, capstyle="round", zorder=z)
    )

# Body and belly
ax.add_patch(
    Ellipse((0, -1.45), 3.4, 3.4,
            facecolor=FUR, edgecolor=OUTLINE, lw=2, zorder=2)
)
ax.add_patch(
    Ellipse((0, -1.65), 1.9, 2.1,
            facecolor=CREAM, edgecolor="none", zorder=3)
)

# Ears
left_ear = [(-1.8, 2.35), (-1.45, 4.0), (-0.30, 2.70)]
right_ear = [(-x, y) for x, y in left_ear]

for ear in (left_ear, right_ear):
    ax.add_patch(
        Polygon(ear, closed=True, facecolor=FUR,
                edgecolor=OUTLINE, lw=2, zorder=3)
    )

left_inner = [(-1.50, 2.85), (-1.43, 3.62), (-0.72, 2.80)]
right_inner = [(-x, y) for x, y in left_inner]

for ear in (left_inner, right_inner):
    ax.add_patch(
        Polygon(ear, closed=True, facecolor=PINK,
                edgecolor="none", alpha=0.75, zorder=3.2)
    )

# Head
ax.add_patch(
    Circle((0, 1.0), 2.0,
           facecolor=FUR, edgecolor=OUTLINE, lw=2, zorder=4)
)

# Forehead stripes
ax.plot([-0.48, -0.34], [2.62, 2.24], color=STRIPE,
        lw=5, solid_capstyle="round", zorder=5)
ax.plot([0, 0], [2.82, 2.38], color=STRIPE,
        lw=5, solid_capstyle="round", zorder=5)
ax.plot([0.48, 0.34], [2.62, 2.24], color=STRIPE,
        lw=5, solid_capstyle="round", zorder=5)

# Eyes and highlights
for x in (-0.70, 0.70):
    ax.add_patch(
        Ellipse((x, 1.35), 0.30, 0.44,
                facecolor=DARK, edgecolor="none", zorder=6)
    )
    ax.add_patch(
        Circle((x - 0.045, 1.45), 0.055,
               facecolor="white", edgecolor="none", zorder=7)
    )

# Blush and muzzle
for x in (-1.15, 1.15):
    ax.add_patch(
        Ellipse((x, 0.72), 0.48, 0.24,
                facecolor=PINK, edgecolor="none", alpha=0.35, zorder=5)
    )

for x in (-0.25, 0.25):
    ax.add_patch(
        Ellipse((x, 0.45), 0.90, 0.65,
                facecolor=CREAM, edgecolor="none", zorder=5)
    )

# Nose
ax.add_patch(
    Polygon([(-0.14, 0.82), (0.14, 0.82), (0, 0.64)],
            closed=True, facecolor=PINK, edgecolor=OUTLINE,
            lw=0.8, zorder=7)
)

# Mouth
ax.plot([0, 0], [0.64, 0.50], color=DARK, lw=1.5, zorder=7)
for x in (-0.12, 0.12):
    ax.add_patch(
        Arc((x, 0.50), 0.30, 0.25, theta1=180, theta2=360,
            edgecolor=DARK, lw=1.5, zorder=7)
    )

# Whiskers
for side in (-1, 1):
    for start_y, end_y in ((0.68, 1.02), (0.50, 0.50), (0.32, 0.02)):
        ax.plot(
            [side * 0.72, side * 2.25],
            [start_y, end_y],
            color=DARK, lw=1.2, alpha=0.7,
            solid_capstyle="round", zorder=6
        )

# Front paws
for paw_x in (-0.78, 0.78):
    ax.add_patch(
        Ellipse((paw_x, -2.55), 1.35, 0.85,
                facecolor=CREAM, edgecolor=OUTLINE, lw=1.5, zorder=5)
    )
    for dx in (-0.18, 0.18):
        ax.plot(
            [paw_x + dx, paw_x + dx],
            [-2.78, -2.42],
            color=OUTLINE, lw=1.1, alpha=0.65, zorder=6
        )

plt.tight_layout()
fig.savefig("cute_kitten.png", dpi=200, bbox_inches="tight",
            facecolor=fig.get_facecolor())
plt.show()
