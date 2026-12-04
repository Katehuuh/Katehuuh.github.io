import numpy as np
import matplotlib.pyplot as plt
from matplotlib.patches import Circle, Ellipse, Polygon, PathPatch
from matplotlib.path import Path


def cubic_bezier(p0, p1, p2, p3, n=80):
    """Evaluate points and derivatives along a cubic Bezier curve."""
    t = np.linspace(0, 1, n)[:, None]
    pts = (
        (1 - t) ** 3 * p0
        + 3 * (1 - t) ** 2 * t * p1
        + 3 * (1 - t) * t**2 * p2
        + t**3 * p3
    )
    dpts = (
        3 * (1 - t) ** 2 * (p1 - p0)
        + 6 * (1 - t) * t * (p2 - p1)
        + 3 * t**2 * (p3 - p2)
    )
    return pts, dpts


def quad_bezier(p0, p1, p2, n=40):
    """Evaluate points along a quadratic Bezier curve."""
    t = np.linspace(0, 1, n)[:, None]
    return (1 - t) ** 2 * p0 + 2 * (1 - t) * t * p1 + t**2 * p2


def make_ear_path(side=1):
    """Return a smooth Path for the outer kitten ear (side=-1 left, +1 right)."""
    verts = [
        (0.55 * side, 2.42),
        (1.05 * side, 3.50),
        (1.75 * side, 4.00),
        (2.15 * side, 3.85),
        (2.55 * side, 3.70),
        (2.52 * side, 2.50),
        (2.18 * side, 1.40),
        (0.55 * side, 2.42),
    ]
    codes = [
        Path.MOVETO,
        Path.CURVE4,
        Path.CURVE4,
        Path.CURVE4,
        Path.CURVE4,
        Path.CURVE4,
        Path.CURVE4,
        Path.CLOSEPOLY,
    ]
    return Path(verts, codes)


def make_inner_ear_path(side=1):
    """Return a smooth Path for the pink inner ear."""
    verts = [
        (0.95 * side, 2.55),
        (1.28 * side, 3.25),
        (1.75 * side, 3.60),
        (1.98 * side, 3.50),
        (2.21 * side, 3.40),
        (2.22 * side, 2.65),
        (2.00 * side, 1.92),
        (1.55 * side, 2.18),
        (0.95 * side, 2.55),
        (0.95 * side, 2.55),
    ]
    codes = [
        Path.MOVETO,
        Path.CURVE4,
        Path.CURVE4,
        Path.CURVE4,
        Path.CURVE4,
        Path.CURVE4,
        Path.CURVE4,
        Path.CURVE3,
        Path.CURVE3,
        Path.CLOSEPOLY,
    ]
    return Path(verts, codes)


def make_body_path():
    """Return a plump sitting pear-shaped body Path."""
    verts = [
        (0.0, -4.0),
        (1.1, -4.0),
        (2.15, -3.9),
        (2.15, -2.9),
        (2.15, -1.9),
        (1.65, -1.0),
        (1.0, -0.7),
        (0.5, -0.5),
        (-0.5, -0.5),
        (-1.0, -0.7),
        (-1.65, -1.0),
        (-2.15, -1.9),
        (-2.15, -2.9),
        (-2.15, -3.9),
        (-1.1, -4.0),
        (0.0, -4.0),
        (0.0, -4.0),
    ]
    codes = [
        Path.MOVETO,
        Path.CURVE4,
        Path.CURVE4,
        Path.CURVE4,
        Path.CURVE4,
        Path.CURVE4,
        Path.CURVE4,
        Path.CURVE4,
        Path.CURVE4,
        Path.CURVE4,
        Path.CURVE4,
        Path.CURVE4,
        Path.CURVE4,
        Path.CURVE4,
        Path.CURVE4,
        Path.CURVE4,
        Path.CLOSEPOLY,
    ]
    return Path(verts, codes)


def draw_heart(ax, cx, cy, size=0.025, color="#FF9EB5", angle_deg=0, zorder=9.5):
    """Draw a cute little tilted heart."""
    t = np.linspace(0, 2 * np.pi, 100)
    x = 16 * np.sin(t) ** 3 * size
    y = (13 * np.cos(t) - 5 * np.cos(2 * t) - 2 * np.cos(3 * t) - np.cos(4 * t)) * size
    rad = np.deg2rad(angle_deg)
    xr = x * np.cos(rad) - y * np.sin(rad) + cx
    yr = x * np.sin(rad) + y * np.cos(rad) + cy
    ax.add_patch(Polygon(np.column_stack([xr, yr]), facecolor=color, edgecolor="none", zorder=zorder))


def draw_sparkle(ax, cx, cy, size=0.25, color="#FFD166", zorder=9.5):
    """Draw a cute 4-pointed sparkle star."""
    inner = size * 0.28
    pts = [
        (cx, cy + size),
        (cx + inner, cy + inner),
        (cx + size, cy),
        (cx + inner, cy - inner),
        (cx, cy - size),
        (cx - inner, cy - inner),
        (cx - size, cy),
        (cx - inner, cy + inner),
    ]
    ax.add_patch(Polygon(pts, facecolor=color, edgecolor="none", zorder=zorder))


def draw_kitten():
    # Soft pastel color palette
    BG_COLOR = "#EAF6F6"
    SHADOW_COLOR = "#D2E8E8"
    FUR_COLOR = "#F7D3A8"
    STRIPE_COLOR = "#E09A63"
    CREAM_COLOR = "#FFF7EC"
    OUTLINE_COLOR = "#5C4033"
    PINK_EAR = "#F6B4C0"
    BLUSH_COLOR = "#FF9EB5"
    NOSE_COLOR = "#F08A9D"
    NOSE_EDGE = "#C9687B"
    EYE_DARK = "#2B1D14"
    EYE_GLOW = "#7A5035"
    COLLAR_COLOR = "#EB7070"
    BELL_COLOR = "#FFD166"

    LW = 2.6

    fig, ax = plt.subplots(figsize=(7, 7))
    fig.patch.set_facecolor(BG_COLOR)
    ax.set_facecolor(BG_COLOR)

    # ------------------------------------------------------------------
    # 1. Ground shadow
    # ------------------------------------------------------------------
    ax.add_patch(
        Ellipse((0.25, -4.05), 5.4, 0.85, facecolor=SHADOW_COLOR, edgecolor="none", zorder=1.0)
    )

    # ------------------------------------------------------------------
    # 2. Curly fluffy tail (with tabby stripes & cream tip)
    # ------------------------------------------------------------------
    p0 = np.array([1.5, -3.5])
    p1 = np.array([3.8, -3.8])
    p2 = np.array([4.5, -2.3])
    p3 = np.array([3.8, -1.35])
    pts, dpts = cubic_bezier(p0, p1, p2, p3, n=80)

    tangents = dpts / np.linalg.norm(dpts, axis=1, keepdims=True)
    normals = np.column_stack([-tangents[:, 1], tangents[:, 0]])
    radii = np.linspace(0.32, 0.40, len(pts))

    left_edge = pts + radii[:, None] * normals
    right_edge = (pts - radii[:, None] * normals)[::-1]

    # Rounded cap at tip
    tip_angle = np.arctan2(tangents[-1, 1], tangents[-1, 0])
    cap_angles = np.linspace(tip_angle + np.pi / 2, tip_angle - np.pi / 2, 24)
    tip_cap = pts[-1] + radii[-1] * np.column_stack([np.cos(cap_angles), np.sin(cap_angles)])

    tail_verts = np.vstack([left_edge, tip_cap, right_edge])
    tail_fill = Polygon(tail_verts, facecolor=FUR_COLOR, edgecolor="none", zorder=2.0)
    ax.add_patch(tail_fill)

    # Tail cream tip & tabby stripes (clipped to tail shape)
    tip_patch = Circle(tuple(pts[-1]), 0.58, facecolor=CREAM_COLOR, edgecolor="none", zorder=2.2)
    ax.add_patch(tip_patch)
    tip_patch.set_clip_path(tail_fill)

    for idx in [26, 44, 60]:
        ang = np.degrees(np.arctan2(tangents[idx, 1], tangents[idx, 0]))
        stripe = Ellipse(
            tuple(pts[idx]), 0.24, 1.2, angle=ang,
            facecolor=STRIPE_COLOR, edgecolor="none", zorder=2.2
        )
        ax.add_patch(stripe)
        stripe.set_clip_path(tail_fill)

    ax.add_patch(
        Polygon(tail_verts, facecolor="none", edgecolor=OUTLINE_COLOR, linewidth=LW, zorder=2.4)
    )

    # ------------------------------------------------------------------
    # 3. Sitting body, cream belly, tabby side stripes & collar
    # ------------------------------------------------------------------
    body_path = make_body_path()
    body_fill = PathPatch(body_path, facecolor=FUR_COLOR, edgecolor="none", zorder=3.0)
    ax.add_patch(body_fill)

    # Cream belly patch
    belly = Ellipse((0, -2.65), 2.15, 2.35, facecolor=CREAM_COLOR, edgecolor="none", zorder=3.2)
    ax.add_patch(belly)
    belly.set_clip_path(body_fill)

    # Subtle side tabby markings on body
    for side in (-1, 1):
        for y_pos, ang in [(-2.35, -18 * side), (-2.85, -10 * side)]:
            b_stripe = Ellipse(
                (2.15 * side, y_pos), 1.15, 0.22, angle=ang,
                facecolor=STRIPE_COLOR, edgecolor="none", zorder=3.2
            )
            ax.add_patch(b_stripe)
            b_stripe.set_clip_path(body_fill)

    # Cute collar hugging right under the chin
    xs = np.linspace(-2.0, 2.0, 50)
    chin_curve = 0.80 - 1.95 * np.sqrt(1 - (xs / 2.45) ** 2)
    collar_top = np.column_stack([xs, chin_curve + 0.12])
    collar_bot = np.column_stack([xs[::-1], (chin_curve - 0.30)[::-1]])
    collar = Polygon(
        np.vstack([collar_top, collar_bot]),
        facecolor=COLLAR_COLOR, edgecolor=OUTLINE_COLOR, linewidth=2.2, zorder=3.3
    )
    ax.add_patch(collar)
    collar.set_clip_path(body_fill)

    # Crisp body outline on top of clipped markings
    ax.add_patch(
        PathPatch(body_path, facecolor="none", edgecolor=OUTLINE_COLOR, linewidth=LW, zorder=3.4)
    )

    # ------------------------------------------------------------------
    # 4. Head & ears (seamless union outline technique)
    # ------------------------------------------------------------------
    head_center = (0.0, 0.80)
    head_w, head_h = 4.90, 3.90

    # Bottom pass: thick double-width outline for seamless exterior border
    for side in (-1, 1):
        ax.add_patch(
            PathPatch(
                make_ear_path(side),
                facecolor=FUR_COLOR, edgecolor=OUTLINE_COLOR, linewidth=LW * 2, zorder=4.0
            )
        )
    ax.add_patch(
        Ellipse(
            head_center, head_w, head_h,
            facecolor=FUR_COLOR, edgecolor=OUTLINE_COLOR, linewidth=LW * 2, zorder=4.0
        )
    )

    # Top pass: fill-only shapes erase internal seams cleanly
    for side in (-1, 1):
        ax.add_patch(
            PathPatch(make_ear_path(side), facecolor=FUR_COLOR, edgecolor="none", zorder=4.5)
        )
    head_fill = Ellipse(head_center, head_w, head_h, facecolor=FUR_COLOR, edgecolor="none", zorder=4.5)
    ax.add_patch(head_fill)

    # Forehead & cheek tabby stripes (clipped to head)
    forehead_stripes = [
        ((0.0, 2.58), 0.28, 1.15, 0),
        ((-0.46, 2.52), 0.24, 0.95, 13),
        ((0.46, 2.52), 0.24, 0.95, -13),
    ]
    for pos, w, h, ang in forehead_stripes:
        st = Ellipse(pos, w, h, angle=ang, facecolor=STRIPE_COLOR, edgecolor="none", zorder=5.0)
        ax.add_patch(st)
        st.set_clip_path(head_fill)

    for side in (-1, 1):
        for y_pos, ang in [(0.35, 8 * side), (-0.05, -4 * side)]:
            cst = Ellipse(
                (2.42 * side, y_pos), 1.05, 0.20, angle=ang,
                facecolor=STRIPE_COLOR, edgecolor="none", zorder=5.0
            )
            ax.add_patch(cst)
            cst.set_clip_path(head_fill)

    # Soft pink inner ears
    for side in (-1, 1):
        ax.add_patch(
            PathPatch(make_inner_ear_path(side), facecolor=PINK_EAR, edgecolor="none", zorder=5.2)
        )

    # ------------------------------------------------------------------
    # 5. Front paws (cute white socks) & golden collar bell
    # ------------------------------------------------------------------
    for side in (-1, 1):
        px, py = 0.64 * side, -3.72
        ax.add_patch(
            Ellipse(
                (px, py), 1.00, 0.78,
                facecolor=CREAM_COLOR, edgecolor=OUTLINE_COLOR, linewidth=LW, zorder=5.5
            )
        )
        # Tiny toe lines
        for offset in (-0.16, 0.16):
            ax.plot(
                [px + offset, px + offset],
                [py - 0.36, py - 0.14],
                color=OUTLINE_COLOR, linewidth=1.9, solid_capstyle="round", zorder=5.6
            )

    # Golden bell on collar
    bell_center = (0.0, -1.56)
    ax.add_patch(
        Circle(bell_center, 0.24, facecolor=BELL_COLOR, edgecolor=OUTLINE_COLOR, linewidth=2.2, zorder=6.0)
    )
    ax.add_patch(
        Circle((-0.07, -1.48), 0.06, facecolor="#FFF6CC", edgecolor="none", zorder=6.1)
    )
    ax.add_patch(
        Circle((0.0, -1.64), 0.045, facecolor=OUTLINE_COLOR, edgecolor="none", zorder=6.1)
    )
    ax.plot(
        [-0.14, 0.14], [-1.64, -1.64],
        color=OUTLINE_COLOR, linewidth=1.6, solid_capstyle="round", zorder=6.1
    )

    # ------------------------------------------------------------------
    # 6. Cute face: blush, big glossy eyes, pink button nose, :3 mouth
    # ------------------------------------------------------------------
    for side in (-1, 1):
        # Rosy blush
        ax.add_patch(
            Ellipse(
                (1.60 * side, -0.08), 0.72, 0.38,
                facecolor=BLUSH_COLOR, edgecolor="none", alpha=0.55, zorder=7.0
            )
        )

        # Big glossy eye
        ex, ey = 1.12 * side, 0.48
        ax.add_patch(Circle((ex, ey), 0.47, facecolor=EYE_DARK, edgecolor="none", zorder=8.0))
        # Subtle warm lower iris glow
        ax.add_patch(
            Ellipse((ex, ey - 0.21), 0.56, 0.28, facecolor=EYE_GLOW, edgecolor="none", alpha=0.85, zorder=8.1)
        )
        # White specular catchlights
        ax.add_patch(Circle((ex - 0.15, ey + 0.16), 0.16, facecolor="#FFFFFF", edgecolor="none", zorder=8.2))
        ax.add_patch(Circle((ex + 0.16, ey - 0.15), 0.065, facecolor="#FFFFFF", edgecolor="none", zorder=8.2))

    # Rounded pink button nose
    nose_verts = [
        (0.0, 0.17),
        (0.21, 0.17),
        (0.23, 0.11),
        (0.13, 0.04),
        (0.05, -0.04),
        (-0.05, -0.04),
        (-0.13, 0.04),
        (-0.23, 0.11),
        (-0.21, 0.17),
        (0.0, 0.17),
        (0.0, 0.17),
    ]
    nose_codes = [
        Path.MOVETO,
        Path.CURVE4,
        Path.CURVE4,
        Path.CURVE4,
        Path.CURVE4,
        Path.CURVE4,
        Path.CURVE4,
        Path.CURVE4,
        Path.CURVE4,
        Path.CURVE4,
        Path.CLOSEPOLY,
    ]
    ax.add_patch(
        PathPatch(
            Path(nose_verts, nose_codes),
            facecolor=NOSE_COLOR, edgecolor=NOSE_EDGE, linewidth=1.6, zorder=8.5
        )
    )

    # Classic :3 cat mouth
    ax.plot([0.0, 0.0], [-0.02, -0.10], color=OUTLINE_COLOR, linewidth=2.3, solid_capstyle="round", zorder=8.5)
    t_left = np.deg2rad(np.linspace(195, 360, 40))
    t_right = np.deg2rad(np.linspace(180, 345, 40))
    ax.plot(
        -0.25 + 0.25 * np.cos(t_left), -0.10 + 0.21 * np.sin(t_left),
        color=OUTLINE_COLOR, linewidth=2.3, solid_capstyle="round", zorder=8.5
    )
    ax.plot(
        0.25 + 0.25 * np.cos(t_right), -0.10 + 0.21 * np.sin(t_right),
        color=OUTLINE_COLOR, linewidth=2.3, solid_capstyle="round", zorder=8.5
    )

    # ------------------------------------------------------------------
    # 7. Curved whiskers
    # ------------------------------------------------------------------
    whisker_defs = [
        ([1.90, 0.12], [2.65, 0.29], [3.40, 0.35]),
        ([1.95, -0.08], [2.72, -0.06], [3.50, -0.12]),
        ([1.85, -0.28], [2.60, -0.40], [3.30, -0.60]),
    ]
    for side in (-1, 1):
        for w0, w1, w2 in whisker_defs:
            w_pts = quad_bezier(
                np.array([w0[0] * side, w0[1]]),
                np.array([w1[0] * side, w1[1]]),
                np.array([w2[0] * side, w2[1]]),
            )
            ax.plot(
                w_pts[:, 0], w_pts[:, 1],
                color=OUTLINE_COLOR, linewidth=1.8, solid_capstyle="round", zorder=9.0
            )

    # ------------------------------------------------------------------
    # 8. Cute floating heart & sparkles
    # ------------------------------------------------------------------
    draw_heart(ax, -3.15, 2.75, size=0.026, color="#FF9EB5", angle_deg=14)
    draw_sparkle(ax, 3.35, 2.95, size=0.28, color="#FFD166")
    draw_sparkle(ax, 3.95, 2.25, size=0.16, color="#F6B4C0")
    draw_sparkle(ax, -3.65, 1.55, size=0.18, color="#FFD166")

    # ------------------------------------------------------------------
    # Final canvas settings
    # ------------------------------------------------------------------
    ax.set_xlim(-5.0, 5.2)
    ax.set_ylim(-4.9, 4.7)
    ax.set_aspect("equal")
    ax.axis("off")

    plt.tight_layout()
    # Uncomment the line below to save the drawing as a high-res PNG:
    # plt.savefig("cute_kitten.png", dpi=300, facecolor=BG_COLOR, bbox_inches="tight")
    plt.show()


if __name__ == "__main__":
    draw_kitten()
