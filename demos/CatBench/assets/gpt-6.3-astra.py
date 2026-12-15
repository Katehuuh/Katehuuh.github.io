import matplotlib.pyplot as plt
from matplotlib.patches import Ellipse, PathPatch
from matplotlib.path import Path

# Set up the canvas
fig, ax = plt.subplots(figsize=(8, 8), facecolor="#FFF0F5")
ax.set_xlim(-4.8, 4.8)
ax.set_ylim(-0.6, 9)
ax.set_aspect("equal")
ax.axis("off")

# Color palette
FUR = "#FFCA8A"
CREAM = "#FFF5E4"
STRIPE = "#E99553"
PINK = "#FFABBC"
INK = "#59372F"


# Helper function for drawing ellipses
def oval(x, y, w, h, color, edge=INK, angle=0):
    ax.add_patch(Ellipse(
        (x, y), w, h, angle=angle,
        facecolor=color, edgecolor=edge, linewidth=2.8
    ))


# Helper function for drawing smooth curves
def curve(points, fill="none", edge=INK, lw=2.8):
    codes = [Path.MOVETO] + [Path.CURVE3] * (len(points) - 1)
    path = Path(points, codes)
    ax.add_patch(PathPatch(
        path, facecolor=fill, edgecolor=edge,
        linewidth=lw, capstyle="round", joinstyle="round"
    ))


# Soft shadow
oval(0.3, 0.1, 7, 0.65, "#EBCFD9", "none")

# Curled tail
curve([
    (1.4, 0.6),
    (4.1, 0.2), (4.2, 2.5),
    (4.3, 3.5), (3.6, 3.3),
    (3.1, 3.2), (3.3, 2.6),
    (3.5, 1.4), (1.5, 1.6),
    (1.4, 1.1), (1.4, 0.6)
], FUR)

# Cream-colored tail tip
curve([
    (4.2, 2.5),
    (4.3, 3.5), (3.6, 3.3),
    (3.1, 3.2), (3.3, 2.6),
    (3.8, 2.3), (4.2, 2.5)
], CREAM)

# Body and fluffy belly
oval(0, 2, 4.1, 3.9, FUR)
oval(0, 1.6, 2.6, 2.8, CREAM, "none")

# Front legs and little paws
for s in [-1, 1]:
    curve([(s * 1.4, 1.8),
           (s * 1.5, 1.3), (s * 1.3, 0.8)])

    oval(s * 0.85, 0.5, 1.55, 0.95, CREAM)

    # Little toes
    for dx in [-0.2, 0.2]:
        x = s * 0.85 + dx
        curve([(x, 0.1), (x - 0.04, 0.25), (x, 0.35)],
              lw=1.7)

# Head with pointy ears and fluffy cheeks
curve([
    (-2.85, 5.6),
    (-3.05, 7.0), (-2.65, 8.1),
    (-2.53, 8.5), (-2.18, 8.3),
    (-1.43, 7.9), (-1.02, 7.3),
    (0, 7.55), (1.02, 7.3),
    (1.43, 7.9), (2.18, 8.3),
    (2.53, 8.5), (2.65, 8.1),
    (3.05, 7.0), (2.85, 5.6),
    (3.3, 4.2), (2.4, 3.4),
    (1.6, 2.6), (0, 2.6),
    (-1.6, 2.6), (-2.4, 3.4),
    (-3.3, 4.2), (-2.85, 5.6)
], FUR)

# Pink inner ears
for s in [-1, 1]:
    curve([
        (s * 2.36, 7.9),
        (s * 2.66, 7.3), (s * 2.51, 6.24),
        (s * 2.14, 6.75), (s * 1.41, 7.09),
        (s * 1.9, 7.68), (s * 2.36, 7.9)
    ], PINK, "none")

# Tabby forehead stripes
for x in [-0.65, 0, 0.65]:
    bottom = 5.4 if x == 0 else 6.0
    curve([
        (x - 0.18, 7.25),
        (x, 7.35), (x + 0.18, 7.25),
        (x, bottom), (x - 0.18, 7.25)
    ], STRIPE, "none")

# Big sparkly eyes
for s in [-1, 1]:
    x = s * 1.2

    oval(x, 5.15, 1.13, 1.42, "#392724")
    oval(x, 4.91, 0.83, 0.77, "#765044", "none")

    # Eye highlights
    oval(x - 0.18, 5.47, 0.38, 0.42, "white", "none")
    oval(x + 0.20, 5.06, 0.17, 0.19, "white", "none")

    # Rosy cheeks
    oval(s * 1.96, 4.34, 0.92, 0.43, "#FF9FA7", "none")

# Fluffy muzzle
for s in [-1, 1]:
    oval(s * 0.38, 4.22, 1.22, 0.91, CREAM, "none")

# Tiny pink nose
curve([
    (-0.24, 4.49),
    (0, 4.58), (0.24, 4.49),
    (0.18, 4.32), (0, 4.25),
    (-0.18, 4.32), (-0.24, 4.49)
], "#FF8FA3", INK, 2)

# Happy little smile
for s in [-1, 1]:
    curve([(0, 4.25),
           (s * 0.22, 3.89), (s * 0.52, 4.18)],
          lw=2.3)

# Whiskers
for s in [-1, 1]:
    for dy in [-0.35, 0, 0.35]:
        curve([
            (s * 2.15, 4.18 + dy * 0.5),
            (s * 2.95, 4.22 + dy),
            (s * 3.65, 4.15 + dy * 1.5)
        ], lw=1.7)

# Floating heart
curve([
    (-3.65, 6.15),
    (-4.65, 6.90), (-4.15, 7.30),
    (-3.85, 7.53), (-3.65, 7.14),
    (-3.35, 7.53), (-3.05, 7.25),
    (-2.75, 6.85), (-3.65, 6.15)
], "#FF7196", "#E6577B", 1.8)

# Save and display the artwork
plt.tight_layout()
plt.savefig("cute_kitten.png", dpi=300, bbox_inches="tight")
plt.show()
