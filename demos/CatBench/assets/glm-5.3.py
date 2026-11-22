import numpy as np
import matplotlib.pyplot as plt
from matplotlib.patches import Circle, Ellipse, Polygon, Arc

# ---------- Colors ----------
FUR        = "#F9C58C"   # light orange
FUR_DARK   = "#E8A65D"   # darker orange (stripes, toes, outline)
INNER_EAR  = "#F9A8B0"   # pink
EYE        = "#3B2B20"   # dark brown
NOSE       = "#F08080"   # pink
BLUSH      = "#FF9E9E"
WHISKER    = "#A9825C"

def shrink(points, factor):
    """Shrink a polygon toward its centroid (for inner ears)."""
    pts = np.array(points)
    c = pts.mean(axis=0)
    return [tuple(c + factor * (p - c)) for p in pts]

def bezier(p0, p1, p2, p3, n=100):
    """Cubic Bezier curve for the tail."""
    t = np.linspace(0, 1, n)[:, None]
    return (1-t)**3 * p0 + 3*(1-t)**2 * t * p1 + 3*(1-t) * t**2 * p2 + t**3 * p3

fig, ax = plt.subplots(figsize=(8, 7.5))
fig.patch.set_facecolor("#FDF6EC")
ax.set_xlim(0, 10)
ax.set_ylim(0, 9)
ax.set_aspect("equal")
ax.axis("off")

# ---------- Tail (drawn first so it peeks out from behind the body) ----------
tail = bezier((6.5, 1.2), (8.3, 1.0), (8.4, 3.3), (7.0, 3.7))
ax.plot(tail[:, 0], tail[:, 1], color=FUR, lw=16,
        solid_capstyle="round", zorder=1)
ax.add_patch(Circle((7.0, 3.7), 0.30, color="#FFF3E0", zorder=1))  # white tail tip

# ---------- Body ----------
ax.add_patch(Ellipse((5, 1.45), 3.8, 2.5, facecolor=FUR,
                     edgecolor=FUR_DARK, lw=2, zorder=2))

# Front paws
for px in (4.25, 5.75):
    ax.add_patch(Ellipse((px, 0.5), 0.9, 0.75, facecolor=FUR,
                         edgecolor=FUR_DARK, lw=1.5, zorder=3))
# Toe lines on paws
for px in (4.1, 4.4, 5.6, 5.9):
    ax.plot([px, px], [0.25, 0.55], color=FUR_DARK, lw=1.5, zorder=4)

# ---------- Ears ----------
left_ear  = [(3.2, 6.2), (2.5, 8.6), (4.9, 6.8)]
right_ear = [(10 - x, y) for x, y in left_ear]
for ear in (left_ear, right_ear):
    ax.add_patch(Polygon(ear, closed=True, facecolor=FUR,
                         edgecolor=FUR_DARK, lw=2, zorder=2))
    ax.add_patch(Polygon(shrink(ear, 0.55), closed=True,
                         facecolor=INNER_EAR, zorder=3))

# ---------- Head ----------
ax.add_patch(Circle((5, 4.6), 2.7, facecolor=FUR,
                    edgecolor=FUR_DARK, lw=2.5, zorder=4))

# Forehead stripes
ax.add_patch(Ellipse((5.0, 6.9), 0.20, 0.75, color=FUR_DARK, zorder=5))
ax.add_patch(Ellipse((4.5, 6.7), 0.16, 0.55, color=FUR_DARK, zorder=5))
ax.add_patch(Ellipse((5.5, 6.7), 0.16, 0.55, color=FUR_DARK, zorder=5))

# ---------- Face ----------
# Eyes with big sparkly highlights
for ex in (4.2, 5.8):
    ax.add_patch(Circle((ex, 5.0), 0.36, color=EYE, zorder=6))
    ax.add_patch(Circle((ex + 0.11, 5.12), 0.12, color="white", zorder=7))

# Nose (tiny upside-down triangle)
ax.add_patch(Polygon([(4.86, 4.25), (5.14, 4.25), (5.0, 4.02)],
                     closed=True, color=NOSE, zorder=6))

# "w" mouth — two downward arcs
for cx in (4.58, 5.42):
    ax.add_patch(Arc((cx, 4.02), 0.84, 0.84, theta1=180, theta2=360,
                     lw=2, color=EYE, zorder=6))

# Blush cheeks
for bx in (3.5, 6.5):
    ax.add_patch(Ellipse((bx, 4.0), 0.7, 0.42, color=BLUSH,
                         alpha=0.55, zorder=5))

# Whiskers
whiskers_left = [((3.2, 4.55), (1.5, 4.85)),
                 ((3.2, 4.30), (1.4, 4.30)),
                 ((3.2, 4.05), (1.5, 3.75))]
for (x1, y1), (x2, y2) in whiskers_left:
    ax.plot([x1, x2], [y1, y2], color=WHISKER, lw=1.5, zorder=5)
    ax.plot([10 - x1, 10 - x2], [y1, y2], color=WHISKER, lw=1.5, zorder=5)

ax.set_title("kitten", fontsize=16, pad=10)

plt.savefig("kitten.png", dpi=150, bbox_inches="tight")
plt.show()
