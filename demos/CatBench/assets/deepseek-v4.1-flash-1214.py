
"""Draw a cute kitten with matplotlib."""
import numpy as np
import matplotlib.pyplot as plt
from matplotlib.patches import Arc, Circle, Ellipse, Polygon

# ---------- palette ----------
BG        = "#FFF9F0"
FUR       = "#F3CBA4"
OUTLINE   = "#5B4334"
INNER_EAR = "#F7B1BC"
NOSE      = "#EE8DA0"
BLUSH     = "#F6A6B5"
EYE       = "#3B2A21"
WHITE     = "#FFFFFF"
SHADOW    = "#D8C3AA"

LW = 3.0  # common outline width

fig, ax = plt.subplots(figsize=(6.5, 7.2), dpi=150)
fig.patch.set_facecolor(BG)
ax.set_facecolor(BG)


def polygon(points, color, *, ec=OUTLINE, lw=LW, z=2.0):
    """Add a rounded polygon to the axes."""
    ax.add_patch(Polygon(points, closed=True, facecolor=color, edgecolor=ec,
                         linewidth=lw, joinstyle="round", zorder=z))


def cubic_bezier(p0, p1, p2, p3, n=140):
    """Sample a cubic Bézier curve and its tangent vectors."""
    t = np.linspace(0.0, 1.0, n)[:, None]
    pts = ((1 - t) ** 3 * p0
           + 3 * (1 - t) ** 2 * t * p1
           + 3 * (1 - t) * t ** 2 * p2
           + t ** 3 * p3)
    d = (3 * (1 - t) ** 2 * (p1 - p0)
         + 6 * (1 - t) * t * (p2 - p1)
         + 3 * t ** 2 * (p3 - p2))
    return pts, d


# ---------- soft ground shadow ----------
ax.add_patch(Ellipse((0.20, -2.84), width=3.4, height=0.32,
                     facecolor=SHADOW, edgecolor="none",
                     alpha=0.55, zorder=0))

# ---------- tail (a tapered Bézier ribbon) ----------
p0 = np.array([1.05, -1.55])
p1 = np.array([2.35, -2.15])
p2 = np.array([3.05, -1.35])
p3 = np.array([2.55, -0.45])

pts, d = cubic_bezier(p0, p1, p2, p3)
d /= np.linalg.norm(d, axis=1, keepdims=True)
normal = np.stack([-d[:, 1], d[:, 0]], axis=1)

r_start, r_end = 0.22, 0.14
radius = np.linspace(r_start, r_end, len(pts))[:, None]

left = pts + normal * radius
right = pts - normal * radius

# rounded tip cap
theta = np.arctan2(normal[-1, 1], normal[-1, 0])
arc_angles = np.linspace(theta, theta - np.pi, 24)
tip = pts[-1] + r_end * np.stack([np.cos(arc_angles), np.sin(arc_angles)], axis=1)

tail_outline = np.vstack([left, tip, right[::-1]])
polygon(tail_outline, FUR, z=1.0)

# ---------- body ----------
ax.add_patch(Ellipse((0, -1.5), width=2.8, height=2.4,
                     facecolor=FUR, edgecolor=OUTLINE,
                     linewidth=LW, zorder=1.2))

# ---------- ears (drawn behind the head) ----------
left_ear_outer  = [(-1.30, 1.65), (-0.60, 2.26), (-1.45, 3.05)]
right_ear_outer = [( 1.30, 1.65), ( 0.60, 2.26), ( 1.45, 3.05)]
left_ear_inner  = [(-1.34, 2.38), (-1.02, 2.58), (-1.40, 2.90)]
right_ear_inner = [( 1.34, 2.38), ( 1.02, 2.58), ( 1.40, 2.90)]

for ear in (left_ear_outer, right_ear_outer):
    polygon(ear, FUR, z=1.4)
for ear in (left_ear_inner, right_ear_inner):
    polygon(ear, INNER_EAR, lw=2.0, z=1.5)

# ---------- head ----------
ax.add_patch(Circle((0, 0.9), radius=1.5, facecolor=FUR,
                    edgecolor=OUTLINE, linewidth=LW, zorder=2.0))

# ---------- front paws ----------
for cx in (-0.72, 0.72):
    ax.add_patch(Ellipse((cx, -2.42), width=0.95, height=0.62,
                         facecolor=FUR, edgecolor=OUTLINE,
                         linewidth=LW, zorder=2.5))
    for dx in (-0.16, 0.16):  # little toe lines
        ax.plot([cx + dx, cx + dx], [-2.60, -2.42],
                color=OUTLINE, lw=2.2, solid_capstyle="round", zorder=2.6)

# ---------- rosy cheeks ----------
for cx in (-0.98, 0.98):
    ax.add_patch(Ellipse((cx, 0.58), width=0.46, height=0.26,
                         facecolor=BLUSH, edgecolor="none",
                         alpha=0.75, zorder=2.7))

# ---------- whiskers ----------
whiskers_left = [
    ((-0.98, 0.71), (-2.12, 0.93)),
    ((-1.02, 0.57), (-2.24, 0.57)),
    ((-0.98, 0.43), (-2.12, 0.21)),
]
for (x0, y0), (x1, y1) in whiskers_left:
    for sign in (1, -1):  # mirror for the right side
        ax.plot([sign * x0, sign * x1], [y0, y1],
                color=OUTLINE, lw=2.2, alpha=0.9,
                solid_capstyle="round", zorder=2.8)

# ---------- big sparkly eyes ----------
for cx in (-0.58, 0.58):
    ax.add_patch(Ellipse((cx, 1.05), width=0.50, height=0.58,
                         facecolor=EYE, edgecolor="none", zorder=3.0))
    # highlights on the same side = light coming from upper left
    ax.add_patch(Circle((cx - 0.075, 1.15), radius=0.075,
                        facecolor=WHITE, edgecolor="none", zorder=3.1))
    ax.add_patch(Circle((cx + 0.075, 0.965), radius=0.035,
                        facecolor=WHITE, edgecolor="none", zorder=3.1))

# ---------- mouth (little "w") ----------
ax.plot([0, 0], [0.56, 0.47], color=OUTLINE, lw=2.6,
        solid_capstyle="round", zorder=3.2)
for cx in (-0.10, 0.10):
    ax.add_patch(Arc((cx, 0.47), width=0.20, height=0.16,
                     theta1=180, theta2=360,
                     edgecolor=OUTLINE, linewidth=2.6, zorder=3.2))

# ---------- nose ----------
nose = [(-0.12, 0.68), (0.12, 0.68), (0.0, 0.55)]
ax.add_patch(Polygon(nose, closed=True, facecolor=NOSE, edgecolor=NOSE,
                     linewidth=4.0, joinstyle="round", zorder=3.3))

# ---------- finishing touches ----------
ax.set_xlim(-2.95, 3.15)
ax.set_ylim(-3.20, 3.50)
ax.set_aspect("equal")
ax.axis("off")
fig.tight_layout()

# fig.savefig("cute_kitten.png", dpi=200, facecolor=fig.get_facecolor())
plt.show()
