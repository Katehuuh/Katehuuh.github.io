import matplotlib.pyplot as plt
from matplotlib.patches import Arc, Circle, Ellipse, Path, PathPatch, Polygon

# Colors
FUR = "#F4A261"
CREAM = "#FFF1D6"
PINK = "#F7A8B8"
DARK = "#513B32"
BACKGROUND = "#FFF7FB"

fig, ax = plt.subplots(figsize=(7, 7))
fig.patch.set_facecolor(BACKGROUND)
ax.set_facecolor(BACKGROUND)

# Ground shadow
ax.add_patch(Ellipse((0, -4.25), 5.5, 0.5, color="#E9D8E2", zorder=0))

# Curved tail, behind the body
tail_path = Path(
    [(1.4, -2.6), (3.8, -3.5), (4.6, -1.0), (3.2, -0.4)],
    [Path.MOVETO, Path.CURVE4, Path.CURVE4, Path.CURVE4],
)
ax.add_patch(
    PathPatch(
        tail_path,
        facecolor="none",
        edgecolor=FUR,
        linewidth=16,
        capstyle="round",
        zorder=1,
    )
)

# Body
ax.add_patch(
    Ellipse(
        (0, -1.9), 3.8, 3.8,
        facecolor=FUR, edgecolor=DARK, linewidth=2, zorder=2
    )
)

# Ears
left_ear = [(-2.15, 2.25), (-1.85, 4.25), (-0.45, 3.0)]
right_ear = [(2.15, 2.25), (1.85, 4.25), (0.45, 3.0)]

for ear in (left_ear, right_ear):
    ax.add_patch(
        Polygon(
            ear, closed=True,
            facecolor=FUR, edgecolor=DARK, linewidth=2, zorder=2
        )
    )

# Inner ears
ax.add_patch(
    Polygon(
        [(-1.8, 2.8), (-1.65, 3.75), (-0.95, 3.05)],
        closed=True, facecolor=PINK, zorder=3
    )
)
ax.add_patch(
    Polygon(
        [(1.8, 2.8), (1.65, 3.75), (0.95, 3.05)],
        closed=True, facecolor=PINK, zorder=3
    )
)

# Head
ax.add_patch(
    Circle(
        (0, 1), 2.45,
        facecolor=FUR, edgecolor=DARK, linewidth=2.5, zorder=4
    )
)

# Forehead stripes
for start, end in [
    ((-0.65, 2.9), (-0.45, 2.35)),
    ((0, 3.15), (0, 2.4)),
    ((0.65, 2.9), (0.45, 2.35)),
]:
    ax.plot(
        [start[0], end[0]], [start[1], end[1]],
        color="#C97B3D", linewidth=5, solid_capstyle="round", zorder=5
    )

# Eyes
for x in (-0.85, 0.85):
    ax.add_patch(Circle((x, 1.25), 0.43, color=DARK, zorder=6))
    ax.add_patch(Circle((x - 0.13, 1.4), 0.13, color="white", zorder=7))
    ax.add_patch(Circle((x + 0.14, 1.1), 0.06, color="white", zorder=7))

# Rosy cheeks
for x in (-1.55, 1.55):
    ax.add_patch(
        Ellipse((x, 0.35), 0.65, 0.32, color=PINK, alpha=0.65, zorder=6)
    )

# Muzzle
for x in (-0.32, 0.32):
    ax.add_patch(
        Ellipse((x, 0.25), 0.75, 0.58, color=CREAM, zorder=6)
    )

# Nose
ax.add_patch(
    Polygon(
        [(-0.18, 0.62), (0.18, 0.62), (0, 0.38)],
        closed=True, facecolor=PINK, edgecolor=DARK, linewidth=1.2, zorder=8
    )
)

# Smiling mouth
for x in (-0.22, 0.22):
    ax.add_patch(
        Arc(
            (x, 0.2), 0.45, 0.4,
            theta1=180, theta2=360,
            edgecolor=DARK, linewidth=2, zorder=8
        )
    )

# Whiskers
whiskers = [
    ((-1.35, 0.45), (-3.5, 0.8)),
    ((-1.4, 0.1), (-3.65, 0.1)),
    ((-1.35, -0.2), (-3.4, -0.6)),
    ((1.35, 0.45), (3.5, 0.8)),
    ((1.4, 0.1), (3.65, 0.1)),
    ((1.35, -0.2), (3.4, -0.6)),
]

for start, end in whiskers:
    ax.plot(
        [start[0], end[0]], [start[1], end[1]],
        color=DARK, linewidth=1.8, solid_capstyle="round", zorder=7
    )

# Front paws
for x in (-1.0, 1.0):
    ax.add_patch(
        Ellipse(
            (x, -3.65), 1.65, 0.9,
            facecolor=CREAM, edgecolor=DARK, linewidth=2, zorder=5
        )
    )
    # Toes
    ax.plot([x - 0.2, x - 0.2], [-3.75, -3.45],
            color=DARK, linewidth=1.2, zorder=6)
    ax.plot([x + 0.2, x + 0.2], [-3.75, -3.45],
            color=DARK, linewidth=1.2, zorder=6)

ax.text(
    0, 4.65, "Mochi the Kitten",
    ha="center", va="center",
    fontsize=20, fontweight="bold", color=DARK
)

ax.set_xlim(-5, 5)
ax.set_ylim(-5, 5)
ax.set_aspect("equal")
ax.axis("off")
fig.subplots_adjust(left=0.02, right=0.98, bottom=0.02, top=0.98)

plt.show()
# To save the picture instead, use:
# plt.savefig("kitten.png", dpi=200, bbox_inches="tight")
