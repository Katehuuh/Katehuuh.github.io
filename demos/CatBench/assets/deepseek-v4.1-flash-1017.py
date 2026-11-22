import matplotlib.pyplot as plt
from matplotlib.patches import Ellipse, Polygon, Circle, PathPatch
from matplotlib.path import Path

# Colors
FUR = "#F7C873"
FUR_LIGHT = "#FFF3DC"
INNER_EAR = "#F6A6BC"
PINK = "#F48FB1"
STRIPE = "#D99A4E"
OUTLINE = "#4A2E2E"
EYE = "#2B1B2F"

# Canvas
fig, ax = plt.subplots(figsize=(8, 8))
fig.patch.set_facecolor("#FFF8F0")
ax.set_facecolor("#FFF8F0")
ax.set_xlim(-5.5, 5.5)
ax.set_ylim(-5.5, 5.5)
ax.set_aspect("equal")
ax.axis("off")

# Ears
left_ear = Polygon(
    [(-2.90, 1.40), (-3.55, 4.25), (-0.85, 2.35)],
    closed=True, facecolor=FUR, edgecolor=OUTLINE,
    linewidth=4, joinstyle="round", zorder=1
)
right_ear = Polygon(
    [(2.90, 1.40), (3.55, 4.25), (0.85, 2.35)],
    closed=True, facecolor=FUR, edgecolor=OUTLINE,
    linewidth=4, joinstyle="round", zorder=1
)
ax.add_patch(left_ear)
ax.add_patch(right_ear)

# Inner ears
left_inner_ear = Polygon(
    [(-2.65, 1.75), (-3.15, 3.60), (-1.28, 2.30)],
    closed=True, facecolor=INNER_EAR, edgecolor="none", zorder=2
)
right_inner_ear = Polygon(
    [(2.65, 1.75), (3.15, 3.60), (1.28, 2.30)],
    closed=True, facecolor=INNER_EAR, edgecolor="none", zorder=2
)
ax.add_patch(left_inner_ear)
ax.add_patch(right_inner_ear)

# Head
head = Ellipse(
    (0, -0.30), width=6.20, height=5.35,
    facecolor=FUR, edgecolor=OUTLINE, linewidth=4, zorder=3
)
ax.add_patch(head)

# Forehead tabby stripes
ax.plot([-0.62, -0.38], [2.05, 1.62],
        color=STRIPE, lw=4.5, solid_capstyle="round", zorder=4)
ax.plot([0.00, 0.00], [2.18, 1.77],
        color=STRIPE, lw=4.5, solid_capstyle="round", zorder=4)
ax.plot([0.62, 0.38], [2.05, 1.62],
        color=STRIPE, lw=4.5, solid_capstyle="round", zorder=4)

# Pale muzzle area
ax.add_patch(Ellipse(
    (-0.48, -0.95), 1.22, 0.76,
    facecolor=FUR_LIGHT, edgecolor="none", alpha=0.95, zorder=4
))
ax.add_patch(Ellipse(
    (0.48, -0.95), 1.22, 0.76,
    facecolor=FUR_LIGHT, edgecolor="none", alpha=0.95, zorder=4
))

# Blush
for cx in (-1.95, 1.95):
    ax.add_patch(Ellipse(
        (cx, -0.98), 0.95, 0.55,
        facecolor=PINK, edgecolor="none", alpha=0.45, zorder=4
    ))

# Eyes
for cx in (-1.30, 1.30):
    ax.add_patch(Ellipse(
        (cx, 0.35), 1.52, 1.68,
        facecolor="white", edgecolor=OUTLINE,
        linewidth=2.5, zorder=5
    ))
    ax.add_patch(Ellipse(
        (cx, 0.31), 0.94, 1.34,
        facecolor=EYE, edgecolor="none", zorder=6
    ))
    ax.add_patch(Circle(
        (cx - 0.25, 0.68), 0.20,
        facecolor="white", edgecolor="none", zorder=7
    ))
    ax.add_patch(Circle(
        (cx + 0.14, 0.09), 0.10,
        facecolor="white", edgecolor="none", zorder=7
    ))

# Whiskers
for sign in (-1, 1):
    ax.plot([sign * 1.05, sign * 4.05], [-0.55, -0.10],
            color=OUTLINE, lw=1.8, solid_capstyle="round", zorder=6)
    ax.plot([sign * 1.08, sign * 4.30], [-0.70, -0.70],
            color=OUTLINE, lw=1.8, solid_capstyle="round", zorder=6)
    ax.plot([sign * 1.05, sign * 4.05], [-0.85, -1.30],
            color=OUTLINE, lw=1.8, solid_capstyle="round", zorder=6)

# Nose
nose = Polygon(
    [(-0.32, -0.55), (0.32, -0.55), (0.00, -0.88)],
    closed=True, facecolor=PINK, edgecolor=OUTLINE,
    linewidth=2, joinstyle="round", zorder=8
)
ax.add_patch(nose)

# Mouth
ax.plot([0, 0], [-0.88, -1.08],
        color=OUTLINE, lw=2.5, solid_capstyle="round", zorder=8)

left_mouth = PathPatch(
    Path(
        [(0, -1.08), (-0.28, -1.32), (-0.75, -1.16)],
        [Path.MOVETO, Path.CURVE3, Path.CURVE3]
    ),
    fill=False, edgecolor=OUTLINE, linewidth=2.5, zorder=8
)

right_mouth = PathPatch(
    Path(
        [(0, -1.08), (0.28, -1.32), (0.75, -1.16)],
        [Path.MOVETO, Path.CURVE3, Path.CURVE3]
    ),
    fill=False, edgecolor=OUTLINE, linewidth=2.5, zorder=8
)

ax.add_patch(left_mouth)
ax.add_patch(right_mouth)

plt.tight_layout()
plt.show()
