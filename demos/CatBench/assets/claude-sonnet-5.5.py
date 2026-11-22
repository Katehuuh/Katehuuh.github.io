import numpy as np
import matplotlib.pyplot as plt
from matplotlib.patches import Ellipse, Circle, Polygon, Arc, PathPatch
from matplotlib.path import Path

# ---------- Colors ----------
BG       = "#FFF3E0"
FUR      = "#F6A04D"
FUR_DARK = "#C96F26"
OUTLINE  = "#8A4B1C"
CREAM    = "#FFF8EE"
PINK     = "#FF8FA3"
EAR_PINK = "#FFC1CC"
CUSHION  = "#F8BBD0"
EYE_GRN  = "#6CC070"

# ---------- Figure setup ----------
FIG_SIZE = 8
fig = plt.figure(figsize=(FIG_SIZE, FIG_SIZE))
ax = fig.add_axes([0, 0, 1, 1])
ax.set_xlim(0, 10)
ax.set_ylim(0, 10)
ax.set_aspect("equal")
ax.axis("off")
fig.patch.set_facecolor(BG)

UNIT = FIG_SIZE * 72 / 10   # points per data unit (for line widths)


def add(patch, z=1):
    patch.set_zorder(z)
    ax.add_patch(patch)
    return patch


def bezier(p0, p1, p2, p3, t):
    p0, p1, p2, p3 = map(np.array, (p0, p1, p2, p3))
    t = np.asarray(t)[:, None]
    pos = ((1-t)**3)*p0 + 3*((1-t)**2)*t*p1 + 3*(1-t)*t**2*p2 + t**3*p3
    tan = 3*((1-t)**2)*(p1-p0) + 6*(1-t)*t*(p2-p1) + 3*t**2*(p3-p2)
    tan /= np.linalg.norm(tan, axis=1, keepdims=True)
    return pos, tan


# ---------- Cushion ----------
add(Ellipse((5, 0.65), 8.6, 1.7, fc=CUSHION, ec="#E58CA8", lw=3), 0)
add(Ellipse((5, 0.85), 7.4, 1.0, fc="#FBCFE0", ec="none", alpha=0.7), 0)

# ---------- Tail ----------
P = [(7.2, 1.2), (9.9, 0.7), (10.0, 3.8), (8.6, 4.3)]
tail_path = Path(P, [Path.MOVETO, Path.CURVE4, Path.CURVE4, Path.CURVE4])
tail_w = 0.45
for width, color in [(tail_w + 0.12, OUTLINE), (tail_w, FUR)]:
    p = PathPatch(tail_path, fc="none", ec=color, lw=width * UNIT,
                  capstyle="round")
    add(p, 1)

# tail stripes
pos, tan = bezier(*P, t=[0.4, 0.58, 0.76])
for (x, y), (tx, ty) in zip(pos, tan):
    nx, ny = -ty, tx
    ax.plot([x - nx*0.2, x + nx*0.2], [y - ny*0.2, y + ny*0.2],
            color=FUR_DARK, lw=5, solid_capstyle="butt", zorder=1.5)

# ---------- Body ----------
add(Ellipse((5, 2.5), 5.2, 4.4, fc=FUR, ec=OUTLINE, lw=3), 2)
add(Ellipse((5, 2.3), 2.5, 2.9, fc=CREAM, ec="none"), 2.1)  # belly/chest

# body stripes
for y, dx in [(3.4, 0), (2.6, 0.12), (1.8, 0.25)]:
    ax.plot([2.55 + dx, 3.15 + dx], [y, y + 0.15], color=FUR_DARK, lw=5,
            solid_capstyle="round", zorder=2.2)
    ax.plot([7.45 - dx, 6.85 - dx], [y, y + 0.15], color=FUR_DARK, lw=5,
            solid_capstyle="round", zorder=2.2)

# front paws
for x in (3.95, 6.05):
    add(Ellipse((x, 0.95), 1.5, 1.0, fc=CREAM, ec=OUTLINE, lw=3), 3)
    for dx in (-0.2, 0.2):  # toe lines
        ax.plot([x + dx, x + dx], [0.7, 0.9], color="#D9B99B", lw=2,
                solid_capstyle="round", zorder=3.1)

# ---------- Ears ----------
left_ear  = [(2.5, 6.3), (2.55, 9.0), (4.5, 7.5)]
right_ear = [(10 - x, y) for x, y in left_ear]
left_in   = [(2.95, 6.9), (3.0, 8.3), (4.0, 7.45)]
right_in  = [(10 - x, y) for x, y in left_in]

for ear in (left_ear, right_ear):
    add(Polygon(ear, closed=True, fc=FUR, ec=OUTLINE, lw=3, joinstyle="round"), 4)
for ear in (left_in, right_in):
    add(Polygon(ear, closed=True, fc=EAR_PINK, ec="none", joinstyle="round"), 4.1)

# ---------- Head ----------
add(Ellipse((5, 5.2), 6.2, 4.7, fc=FUR, ec=OUTLINE, lw=3), 5)

# forehead stripes
for x, length, tilt in [(4.4, 0.7, -0.12), (5.0, 0.95, 0), (5.6, 0.7, 0.12)]:
    ax.plot([x + tilt, x], [7.5, 7.5 - length], color=FUR_DARK, lw=5,
            solid_capstyle="round", zorder=5.2)

# cheek fluff / muzzle
add(Ellipse((4.5, 4.45), 1.25, 0.95, fc=CREAM, ec="none"), 5.3)
add(Ellipse((5.5, 4.45), 1.25, 0.95, fc=CREAM, ec="none"), 5.3)

# ---------- Eyes ----------
for ex in (3.8, 6.2):
    ey = 5.45
    add(Circle((ex, ey), 0.68, fc="white", ec=OUTLINE, lw=2.5), 6)
    add(Circle((ex, ey), 0.58, fc=EYE_GRN, ec="none"), 6.1)
    add(Circle((ex, ey), 0.40, fc="#1E1E1E", ec="none"), 6.2)
    add(Circle((ex + 0.17, ey + 0.20), 0.17, fc="white", ec="none"), 6.3)
    add(Circle((ex - 0.15, ey - 0.17), 0.08, fc="white", ec="none"), 6.3)

# ---------- Blush ----------
for bx in (2.75, 7.25):
    add(Ellipse((bx, 4.5), 0.95, 0.55, fc=PINK, ec="none", alpha=0.45), 6)

# ---------- Nose & mouth ----------
add(Polygon([(4.78, 4.98), (5.22, 4.98), (5.0, 4.72)], closed=True,
            fc=PINK, ec="#D9627A", lw=2, joinstyle="round"), 7)
ax.plot([5, 5], [4.72, 4.45], color=OUTLINE, lw=2.2,
        solid_capstyle="round", zorder=7)
add(Arc((4.75, 4.45), 0.5, 0.42, theta1=180, theta2=360,
        ec=OUTLINE, lw=2.2), 7)
add(Arc((5.25, 4.45), 0.5, 0.42, theta1=180, theta2=360,
        ec=OUTLINE, lw=2.2), 7)

# ---------- Whiskers ----------
whiskers = [
    [(3.85, 4.75), (1.6, 5.10)],
    [(3.80, 4.55), (1.4, 4.55)],
    [(3.85, 4.35), (1.7, 4.00)],
]
for (x0, y0), (x1, y1) in whiskers:
    for mirror in (False, True):
        xs = [x0, x1] if not mirror else [10 - x0, 10 - x1]
        ax.plot(xs, [y0, y1], color="#6B4A35", lw=1.8,
                solid_capstyle="round", zorder=7)

# ---------- Decorations ----------
ax.text(1.2, 8.6, "♥", color=PINK, fontsize=26, ha="center", va="center",
        rotation=15, zorder=8)
ax.text(8.9, 8.2, "♥", color="#FF6F91", fontsize=18, ha="center", va="center",
        rotation=-15, zorder=8)
ax.text(8.2, 9.2, "✦", color="#FFC857", fontsize=16, ha="center", va="center",
        zorder=8)
ax.text(1.8, 7.5, "✦", color="#FFC857", fontsize=12, ha="center", va="center",
        zorder=8)
ax.text(5, 9.55, "meow~", color=OUTLINE, fontsize=22, fontstyle="italic",
        fontweight="bold", ha="center", va="center", zorder=8)

plt.savefig("kitten.png", dpi=200, facecolor=fig.get_facecolor())
plt.show()
