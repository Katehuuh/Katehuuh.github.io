import numpy as np
import matplotlib.pyplot as plt
from matplotlib.patches import Arc, Circle, Ellipse, PathPatch, Polygon
from matplotlib.path import Path


# --- Color Palette (easy to tweak for a grey, black, or calico kitten!) ---
BG_OUTER   = "#FFF7EE"   # Soft cream background
BG_CIRCLE  = "#E6F2F0"   # Pastel mint circular backdrop
SHADOW     = "#C5D4D1"   # Subtle ground shadow

FUR        = "#F6BE8C"   # Warm ginger/peach fur
FUR_STRIPE = "#D98A4E"   # Tabby stripe accent
CREAM      = "#FFF6EB"   # Belly, muzzle, paws, and tail tip
PINK_INNER = "#F6B0B8"   # Inner ears and nose
PINK_BLUSH = "#F596A5"   # Rosy cheeks

COLLAR     = "#E76F51"   # Coral collar
BELL       = "#F7CF5C"   # Golden bell
EYE_DARK   = "#3B261F"   # Deep warm espresso (eyes & outlines)
EYE_WARM   = "#7D4F38"   # Soft amber highlight inside eyes
HEART_1    = "#F497A6"
HEART_2    = "#EE7E7A"
SPARKLE    = "#F7CF5C"

OUTLINE_LW = 2.6


# --- Geometry Helpers ---
def add_bezier_patch(ax, vertices, codes, zorder=1, **kwargs):
    path = Path(vertices, codes)
    patch = PathPatch(path, zorder=zorder, **kwargs)
    ax.add_patch(patch)
    return patch


def make_tail_polygon(p0, p1, p2, p3, r_start=0.24, r_end=0.31, n=60):
    """Build a smooth, scalable tapered Bezier tail polygon with a round tip."""
    p0, p1, p2, p3 = map(lambda p: np.asarray(p, dtype=float), (p0, p1, p2, p3))
    t = np.linspace(0.0, 1.0, n)[:, None]
    u = 1.0 - t

    pts = (
        (u**3) * p0
        + 3 * (u**2) * t * p1
        + 3 * u * (t**2) * p2
        + (t**3) * p3
    )
    deriv = (
        3 * (u**2) * (p1 - p0)
        + 6 * u * t * (p2 - p1)
        + 3 * (t**2) * (p3 - p2)
    )
    tangents = deriv / np.linalg.norm(deriv, axis=1, keepdims=True)
    normals = np.column_stack((-tangents[:, 1], tangents[:, 0]))
    radii = r_start + (r_end - r_start) * t

    right_edge = pts + radii * normals
    left_edge = (pts - radii * normals)[::-1]

    # Semicircular rounded tip facing forward along tangents[-1]
    theta_n = np.arctan2(normals[-1, 1], normals[-1, 0])
    cap_angles = np.linspace(theta_n, theta_n - np.pi, 22)[1:-1]
    cap = pts[-1] + r_end * np.column_stack((np.cos(cap_angles), np.sin(cap_angles)))

    polygon_pts = np.vstack((right_edge, cap, left_edge))
    return polygon_pts, pts, tangents


def add_heart(ax, center, scale=0.25, angle_deg=0.0, color=HEART_1, zorder=10):
    t = np.linspace(0, 2 * np.pi, 100)
    x = 16 * np.sin(t) ** 3
    y = 13 * np.cos(t) - 5 * np.cos(2 * t) - 2 * np.cos(3 * t) - np.cos(4 * t)
    pts = np.column_stack((x, y)) / 16.0 * scale

    rad = np.radians(angle_deg)
    rot = np.array([[np.cos(rad), -np.sin(rad)], [np.sin(rad), np.cos(rad)]])
    pts = pts @ rot.T + np.asarray(center)

    patch = Polygon(pts, closed=True, facecolor=color, edgecolor="none", zorder=zorder)
    ax.add_patch(patch)


def add_sparkle(ax, center, radius=0.22, color=SPARKLE, zorder=10):
    cx, cy = center
    angles = np.array([0, np.pi / 2, np.pi, 3 * np.pi / 2, 2 * np.pi])
    verts = [(cx + radius * np.cos(angles[0]), cy + radius * np.sin(angles[0]))]
    codes = [Path.MOVETO]

    for nxt in angles[1:]:
        verts.append((cx, cy))  # Pull edges gently inward toward center
        verts.append((cx + radius * np.cos(nxt), cy + radius * np.sin(nxt)))
        codes.extend([Path.CURVE3, Path.CURVE3])

    verts.append((0, 0))
    codes.append(Path.CLOSEPOLY)
    add_bezier_patch(ax, verts, codes, facecolor=color, edgecolor="none", zorder=zorder)


def rotated_offset(center, dx, dy, angle_deg):
    rad = np.radians(angle_deg)
    return (
        center[0] + dx * np.cos(rad) - dy * np.sin(rad),
        center[1] + dx * np.sin(rad) + dy * np.cos(rad),
    )


def draw_kitten():
    fig = plt.figure(figsize=(7, 7), facecolor=BG_OUTER)
    ax = fig.add_axes([0, 0, 1, 1], facecolor=BG_OUTER)
    ax.set_xlim(-4.35, 4.35)
    ax.set_ylim(-4.35, 4.35)
    ax.set_aspect("equal")
    ax.axis("off")

    # 1. Backdrop circle & ground shadow
    ax.add_patch(Circle((0, 0.1), 3.65, facecolor=BG_CIRCLE, edgecolor="none", zorder=0))
    ax.add_patch(Ellipse((0, -3.50), 4.05, 0.66, facecolor=SHADOW, edgecolor="none", zorder=1))

    # 2. Curly tail (behind body)
    tail_poly, tail_pts, tail_tan = make_tail_polygon(
        (1.15, -3.05), (2.75, -3.05), (3.35, -1.70), (2.68, -0.78),
        r_start=0.25, r_end=0.31,
    )
    tail_fill = Polygon(tail_poly, closed=True, facecolor=FUR, edgecolor="none", zorder=2.0)
    ax.add_patch(tail_fill)

    # Tabby stripes & cream tip clipped cleanly to tail silhouette
    for idx in (19, 30, 41):
        px, py = tail_pts[idx]
        tx, ty = tail_tan[idx]
        ang = np.degrees(np.arctan2(ty, tx))
        stripe = Ellipse((px, py), 0.19, 0.90, angle=ang, facecolor=FUR_STRIPE, edgecolor="none", zorder=2.2)
        ax.add_patch(stripe)
        stripe.set_clip_path(tail_fill)

    tip_center = tail_pts[-1] + 0.04 * tail_tan[-1]
    tip_patch = Circle(tip_center, 0.42, facecolor=CREAM, edgecolor="none", zorder=2.2)
    ax.add_patch(tip_patch)
    tip_patch.set_clip_path(tail_fill)

    ax.add_patch(Polygon(
        tail_poly, closed=True, facecolor="none",
        edgecolor=EYE_DARK, lw=OUTLINE_LW, joinstyle="round", zorder=2.5,
    ))

    # 3. Sitting body (pear-shaped cubic Bezier)
    body_verts = [
        (0.00, -0.40),
        (1.25, -0.40), (1.72, -1.20), (1.68, -2.50),
        (1.65, -3.15), (1.32, -3.45), (0.95, -3.45),
        (0.40, -3.52), (-0.40, -3.52), (-0.95, -3.45),
        (-1.32, -3.45), (-1.65, -3.15), (-1.68, -2.50),
        (-1.72, -1.20), (-1.25, -0.40), (0.00, -0.40),
        (0.00, 0.00),
    ]
    body_codes = [Path.MOVETO] + [Path.CURVE4] * 15 + [Path.CLOSEPOLY]
    body_fill = add_bezier_patch(ax, body_verts, body_codes, facecolor=FUR, edgecolor="none", zorder=3.0)

    # Cream belly patch
    belly = Ellipse((0, -2.28), 1.80, 2.08, facecolor=CREAM, edgecolor="none", zorder=3.2)
    ax.add_patch(belly)
    belly.set_clip_path(body_fill)

    # Side tabby stripes clipped to body
    for side in (-1, 1):
        for y_pos, width, ang in ((-1.78, 0.85, -10), (-2.22, 0.92, -4), (-2.66, 0.80, 4)):
            stripe = Ellipse(
                (side * 1.48, y_pos), width, 0.17, angle=side * ang,
                facecolor=FUR_STRIPE, edgecolor="none", zorder=3.3,
            )
            ax.add_patch(stripe)
            stripe.set_clip_path(body_fill)

    add_bezier_patch(
        ax, body_verts, body_codes, facecolor="none",
        edgecolor=EYE_DARK, lw=OUTLINE_LW, joinstyle="round", zorder=3.8,
    )

    # 4. Back paws (little white socks peeking out at sides)
    for side in (-1, 1):
        cx, cy, ang = side * 1.14, -3.18, -side * 10
        ax.add_patch(Ellipse(
            (cx, cy), 0.72, 0.50, angle=ang,
            facecolor=CREAM, edgecolor=EYE_DARK, lw=OUTLINE_LW, zorder=4.2,
        ))
        for dx in (side * 0.06, side * 0.20):
            x0, y0 = rotated_offset((cx, cy), dx, -0.22, ang)
            x1, y1 = rotated_offset((cx, cy), dx, -0.10, ang)
            ax.plot([x0, x1], [y0, y1], color=EYE_DARK, lw=2.0, solid_capstyle="round", zorder=4.3)

    # 5. Front paws & gentle sitting leg lines
    for side in (-1, 1):
        cx, cy = side * 0.38, -3.27
        ax.add_patch(Ellipse(
            (cx, cy), 0.74, 0.52,
            facecolor=CREAM, edgecolor=EYE_DARK, lw=OUTLINE_LW, zorder=4.8,
        ))
        for dx in (-0.11, 0.11):
            ax.plot(
                [cx + dx, cx + dx], [-3.51, -3.37],
                color=EYE_DARK, lw=2.0, solid_capstyle="round", zorder=4.9,
            )

        # Outer leg line curving softly upward from paw
        leg_verts = [(side * 0.75, -3.19), (side * 0.75, -2.74), (side * 0.66, -2.26)]
        add_bezier_patch(
            ax, leg_verts, [Path.MOVETO, Path.CURVE3, Path.CURVE3],
            facecolor="none", edgecolor=EYE_DARK, lw=OUTLINE_LW, capstyle="round", zorder=5.0,
        )

    # Short line separating front legs
    ax.plot([0, 0], [-3.26, -2.68], color=EYE_DARK, lw=OUTLINE_LW, solid_capstyle="round", zorder=5.0)

    # 6. Rounded ears (tucked behind head contour)
    for side in (-1, 1):
        ear_verts = [
            (side * 0.60, 2.00),
            (side * 0.95, 2.88), (side * 1.72, 3.32),
            (side * 1.96, 3.45), (side * 2.08, 3.16),
            (side * 2.38, 2.20), (side * 2.15, 1.15),
            (0.00, 0.00),
        ]
        ear_codes = [Path.MOVETO] + [Path.CURVE3] * 6 + [Path.CLOSEPOLY]
        add_bezier_patch(
            ax, ear_verts, ear_codes,
            facecolor=FUR, edgecolor=EYE_DARK, lw=OUTLINE_LW, joinstyle="round", zorder=6.0,
        )

        inner_verts = [
            (side * 1.00, 2.15),
            (side * 1.22, 2.75), (side * 1.69, 3.00),
            (side * 1.82, 3.08), (side * 1.89, 2.91),
            (side * 2.08, 2.35), (side * 1.95, 1.65),
            (0.00, 0.00),
        ]
        add_bezier_patch(
            ax, inner_verts, ear_codes,
            facecolor=PINK_INNER, edgecolor="none", zorder=6.3,
        )

    # 7. Collar strap (behind head bottom, in front of body)
    collar_verts = [
        (-1.02, -0.58),
        (0.00, -1.26), (1.02, -0.58),
        (1.18, -0.82),
        (0.00, -1.52), (-1.18, -0.82),
        (0.00, 0.00),
    ]
    collar_codes = [
        Path.MOVETO,
        Path.CURVE3, Path.CURVE3,
        Path.LINETO,
        Path.CURVE3, Path.CURVE3,
        Path.CLOSEPOLY,
    ]
    add_bezier_patch(
        ax, collar_verts, collar_codes,
        facecolor=COLLAR, edgecolor=EYE_DARK, lw=OUTLINE_LW, joinstyle="round", zorder=7.0,
    )

    # 8. Plump kitten head
    head_verts = [
        (0.00, 2.55),
        (1.35, 2.55), (2.38, 1.75), (2.38, 0.65),
        (2.38, -0.35), (1.25, -0.82), (0.00, -0.82),
        (-1.25, -0.82), (-2.38, -0.35), (-2.38, 0.65),
        (-2.38, 1.75), (-1.35, 2.55), (0.00, 2.55),
        (0.00, 0.00),
    ]
    head_codes = [Path.MOVETO] + [Path.CURVE4] * 12 + [Path.CLOSEPOLY]
    head_fill = add_bezier_patch(ax, head_verts, head_codes, facecolor=FUR, edgecolor="none", zorder=8.0)

    # Forehead & cheek tabby markings clipped cleanly to head silhouette
    head_stripes = [
        Ellipse((0.00, 2.24), 0.22, 0.72, angle=0, facecolor=FUR_STRIPE, edgecolor="none", zorder=8.2),
        Ellipse((-0.44, 2.24), 0.19, 0.58, angle=14, facecolor=FUR_STRIPE, edgecolor="none", zorder=8.2),
        Ellipse((0.44, 2.24), 0.19, 0.58, angle=-14, facecolor=FUR_STRIPE, edgecolor="none", zorder=8.2),
    ]
    for side in (-1, 1):
        head_stripes.extend([
            Ellipse((side * 2.28, 0.90), 0.58, 0.18, angle=side * 12, facecolor=FUR_STRIPE, edgecolor="none", zorder=8.2),
            Ellipse((side * 2.35, 0.50), 0.50, 0.17, angle=side * 2, facecolor=FUR_STRIPE, edgecolor="none", zorder=8.2),
        ])
    for stripe in head_stripes:
        ax.add_patch(stripe)
        stripe.set_clip_path(head_fill)

    add_bezier_patch(
        ax, head_verts, head_codes, facecolor="none",
        edgecolor=EYE_DARK, lw=OUTLINE_LW, joinstyle="round", zorder=8.5,
    )

    # 9. Golden bell hanging beneath chin
    ax.add_patch(Circle((0, -1.00), 0.07, facecolor="none", edgecolor=EYE_DARK, lw=2.2, zorder=8.8))
    ax.add_patch(Circle((0, -1.26), 0.24, facecolor=BELL, edgecolor=EYE_DARK, lw=OUTLINE_LW, zorder=9.0))
    ax.plot([-0.14, 0.14], [-1.30, -1.30], color=EYE_DARK, lw=2.0, solid_capstyle="round", zorder=9.1)
    ax.add_patch(Circle((0, -1.38), 0.04, facecolor=EYE_DARK, edgecolor="none", zorder=9.1))
    ax.add_patch(Ellipse((-0.09, -1.16), 0.09, 0.05, angle=35, facecolor="#FFFFFF", alpha=0.85, zorder=9.1))

    # 10. Soft muzzle pad & rosy blush
    ax.add_patch(Ellipse((0, 0.08), 1.04, 0.60, facecolor=CREAM, edgecolor="none", alpha=0.82, zorder=8.8))
    for side in (-1, 1):
        ax.add_patch(Ellipse(
            (side * 1.48, 0.25), 0.62, 0.30,
            facecolor=PINK_BLUSH, edgecolor="none", alpha=0.55, zorder=8.8,
        ))

    # 11. Big shiny kitten eyes
    for side in (-1, 1):
        ex, ey = side * 0.92, 0.72
        eye_base = Ellipse((ex, ey), 0.86, 0.96, facecolor=EYE_DARK, edgecolor="none", zorder=9.2)
        ax.add_patch(eye_base)

        # Warm lower iris tint clipped inside eye
        iris = Ellipse((ex, ey - 0.17), 0.68, 0.50, facecolor=EYE_WARM, edgecolor="none", zorder=9.3)
        ax.add_patch(iris)
        iris.set_clip_path(eye_base)

        # Crisp white sparkles
        ax.add_patch(Ellipse((ex - 0.16, ey + 0.21), 0.26, 0.29, angle=18, facecolor="#FFFFFF", zorder=9.4))
        ax.add_patch(Circle((ex + 0.18, ey - 0.20), 0.068, facecolor="#FFFFFF", zorder=9.4))

        # Tiny upper-outer eyelash accent
        if side == 1:
            t1, t2 = 18, 95
        else:
            t1, t2 = 85, 162
        ax.add_patch(Arc(
            (ex, ey + 0.02), 0.90, 1.00, theta1=t1, theta2=t2,
            edgecolor=EYE_DARK, lw=2.4, capstyle="round", zorder=9.5,
        ))

    # 12. Cute pink nose & :3 mouth
    nose_verts = [
        (-0.15, 0.31),
        (0.00, 0.36), (0.15, 0.31),
        (0.14, 0.24), (0.00, 0.18),
        (-0.14, 0.24), (-0.15, 0.31),
        (0.00, 0.00),
    ]
    nose_codes = [Path.MOVETO] + [Path.CURVE3] * 6 + [Path.CLOSEPOLY]
    add_bezier_patch(
        ax, nose_verts, nose_codes,
        facecolor=PINK_INNER, edgecolor=EYE_DARK, lw=2.0, joinstyle="round", zorder=9.5,
    )
    ax.add_patch(Ellipse((-0.04, 0.285), 0.075, 0.038, angle=12, facecolor="#FFFFFF", alpha=0.85, zorder=9.6))

    ax.plot([0, 0], [0.18, 0.09], color=EYE_DARK, lw=2.2, solid_capstyle="round", zorder=9.5)
    ax.add_patch(Arc((-0.18, 0.09), 0.36, 0.27, theta1=195, theta2=360, edgecolor=EYE_DARK, lw=2.2, capstyle="round", zorder=9.5))
    ax.add_patch(Arc((0.18, 0.09), 0.36, 0.27, theta1=180, theta2=345, edgecolor=EYE_DARK, lw=2.2, capstyle="round", zorder=9.5))

    # 13. Gently curved whiskers
    whiskers = [
        ((1.82, 0.42), (2.40, 0.56), (2.96, 0.52)),
        ((1.86, 0.26), (2.45, 0.28), (3.04, 0.18)),
        ((1.80, 0.10), (2.35, 0.02), (2.88, -0.18)),
    ]
    for side in (-1, 1):
        for p0, p1, p2 in whiskers:
            verts = [(side * p0[0], p0[1]), (side * p1[0], p1[1]), (side * p2[0], p2[1])]
            add_bezier_patch(
                ax, verts, [Path.MOVETO, Path.CURVE3, Path.CURVE3],
                facecolor="none", edgecolor=EYE_DARK, lw=2.0, capstyle="round", zorder=9.6,
            )

    # 14. Floating hearts & sparkles
    add_heart(ax, (2.75, 2.15), scale=0.26, angle_deg=-14, color=HEART_1, zorder=10)
    add_heart(ax, (3.10, 2.72), scale=0.15, angle_deg=12, color=HEART_2, zorder=10)
    add_sparkle(ax, (-2.72, 2.15), radius=0.24, color=SPARKLE, zorder=10)
    add_sparkle(ax, (-2.95, 2.78), radius=0.14, color=SPARKLE, zorder=10)

    # Uncomment to save as a high-res PNG:
    # plt.savefig("cute_kitten.png", dpi=200, facecolor=BG_OUTER)
    plt.show()


if __name__ == "__main__":
    draw_kitten()
