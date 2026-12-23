import matplotlib.pyplot as plt
import matplotlib.patches as patches
from matplotlib.path import Path
import numpy as np


def draw_ear(ax, side, fur_color, inner_color, outline_color, lw=3):
    """Draw a smoothly rounded outer and inner cat ear (side: -1=left, 1=right)."""
    outer_verts = [
        (side * 2.00, 1.30),  # start (tucked behind head)
        (side * 2.15, 2.30),  # ctrl 1
        (side * 2.15, 3.25),  # ctrl 2
        (side * 1.85, 3.30),  # smooth tip
        (side * 1.55, 3.35),  # ctrl 1
        (side * 1.00, 2.80),  # ctrl 2
        (side * 0.55, 2.20),  # end (tucked behind head)
        (side * 2.00, 1.30),  # close
    ]
    codes = [
        Path.MOVETO,
        Path.CURVE4, Path.CURVE4, Path.CURVE4,
        Path.CURVE4, Path.CURVE4, Path.CURVE4,
        Path.CLOSEPOLY,
    ]
    outer_ear = patches.PathPatch(
        Path(outer_verts, codes),
        facecolor=fur_color,
        edgecolor=outline_color,
        linewidth=lw,
        joinstyle="round",
        zorder=5.0,
    )
    ax.add_patch(outer_ear)

    inner_verts = [
        (side * 1.72, 1.65),
        (side * 1.82, 2.25),
        (side * 1.82, 2.82),
        (side * 1.66, 2.86),
        (side * 1.50, 2.90),
        (side * 1.12, 2.55),
        (side * 0.85, 2.15),
        (side * 1.72, 1.65),
    ]
    inner_ear = patches.PathPatch(
        Path(inner_verts, codes),
        facecolor=inner_color,
        edgecolor="none",
        zorder=5.1,
    )
    ax.add_patch(inner_ear)


def draw_tail(ax, fur_color, tip_color, outline_color):
    """Draw a plush, curling cubic-Bezier tail in data coordinates."""
    t = np.linspace(0, 1, 90)
    p0 = np.array([0.80, -2.60])
    p1 = np.array([2.60, -2.90])
    p2 = np.array([3.45, -1.50])
    p3 = np.array([2.55, -0.55])

    # Evaluate cubic Bezier curve
    pts = (
        ((1 - t) ** 3)[:, None] * p0
        + (3 * (1 - t) ** 2 * t)[:, None] * p1
        + (3 * (1 - t) * t ** 2)[:, None] * p2
        + (t ** 3)[:, None] * p3
    )

    for i, (x, y) in enumerate(pts):
        # Outline layer
        ax.add_patch(patches.Circle((x, y), 0.34, facecolor=outline_color, edgecolor="none", zorder=1.0))
        # Inner fur layer
        ax.add_patch(patches.Circle((x, y), 0.285, facecolor=fur_color, edgecolor="none", zorder=1.1))
        # Soft cream tail tip
        if t[i] >= 0.78:
            ax.add_patch(patches.Circle((x, y), 0.285, facecolor=tip_color, edgecolor="none", zorder=1.2))


def draw_heart(ax, cx, cy, scale=0.022, angle_deg=-15, color="#F5B7B1", edge="#D98880", zorder=11):
    """Draw a tilted parametric heart."""
    t = np.linspace(0, 2 * np.pi, 100)
    x = 16 * np.sin(t) ** 3 * scale
    y = (13 * np.cos(t) - 5 * np.cos(2 * t) - 2 * np.cos(3 * t) - np.cos(4 * t)) * scale
    rad = np.deg2rad(angle_deg)
    xr = x * np.cos(rad) - y * np.sin(rad) + cx
    yr = x * np.sin(rad) + y * np.cos(rad) + cy
    ax.fill(xr, yr, facecolor=color, edgecolor=edge, linewidth=1.4, zorder=zorder)


def draw_sparkle(ax, cx, cy, r=0.22, color="#FFFDF9", edge="#F4D03F", zorder=11):
    """Draw a cute 4-point sparkle using an astroid curve."""
    t = np.linspace(0, 2 * np.pi, 80)
    x = cx + r * (np.cos(t) ** 3)
    y = cy + r * (np.sin(t) ** 3)
    ax.fill(x, y, facecolor=color, edgecolor=edge, linewidth=1.2, zorder=zorder)


def draw_kitten():
    # Soft, warm color palette
    BG_COLOR = "#EBF5FB"
    SHADOW_COLOR = "#D4E6F1"
    FUR_COLOR = "#F5CBA7"
    STRIPE_COLOR = "#DC8C50"
    CREAM_COLOR = "#FFFDF9"
    PINK_COLOR = "#F1948A"
    BLUSH_COLOR = "#F5B7B1"
    OUTLINE_COLOR = "#5C4033"
    EYE_DARK = "#2C1E18"
    EYE_IRIS = "#875A3E"
    COLLAR_COLOR = "#48C9B0"
    BELL_COLOR = "#F4D03F"

    fig, ax = plt.subplots(figsize=(7, 7), dpi=100)
    fig.patch.set_facecolor(BG_COLOR)
    ax.set_facecolor(BG_COLOR)
    fig.subplots_adjust(left=0.02, right=0.98, bottom=0.02, top=0.98)

    # 1. Ground shadow
    ax.add_patch(patches.Ellipse((0, -3.15), 4.2, 0.72, facecolor=SHADOW_COLOR, edgecolor="none", zorder=0.0))

    # 2. Curling tail
    draw_tail(ax, FUR_COLOR, CREAM_COLOR, OUTLINE_COLOR)

    # 3. Body & belly patch (clipped to body)
    body_fill = patches.Ellipse((0, -1.75), 3.25, 2.70, facecolor=FUR_COLOR, edgecolor="none", zorder=2.0)
    ax.add_patch(body_fill)

    belly = patches.Ellipse((0, -1.95), 1.95, 1.85, facecolor=CREAM_COLOR, edgecolor="none", zorder=2.1)
    ax.add_patch(belly)
    belly.set_clip_path(body_fill)

    body_outline = patches.Ellipse((0, -1.75), 3.25, 2.70, facecolor="none", edgecolor=OUTLINE_COLOR, linewidth=3, zorder=2.5)
    ax.add_patch(body_outline)

    # 4. Ears
    draw_ear(ax, -1, FUR_COLOR, PINK_COLOR, OUTLINE_COLOR, lw=3)
    draw_ear(ax, 1, FUR_COLOR, PINK_COLOR, OUTLINE_COLOR, lw=3)

    # 5. Head & tabby stripes (clipped to head)
    head_fill = patches.Ellipse((0, 0.80), 4.40, 3.50, facecolor=FUR_COLOR, edgecolor="none", zorder=6.0)
    ax.add_patch(head_fill)

    stripes = [
        # Forehead stripes
        patches.Ellipse((0.00, 2.22), 0.24, 0.62, facecolor=STRIPE_COLOR, edgecolor="none", zorder=6.1),
        patches.Ellipse((-0.46, 2.18), 0.22, 0.52, angle=12, facecolor=STRIPE_COLOR, edgecolor="none", zorder=6.1),
        patches.Ellipse((0.46, 2.18), 0.22, 0.52, angle=-12, facecolor=STRIPE_COLOR, edgecolor="none", zorder=6.1),
        # Cheek stripes
        patches.Ellipse((-2.05, 0.85), 0.60, 0.18, angle=-8, facecolor=STRIPE_COLOR, edgecolor="none", zorder=6.1),
        patches.Ellipse((-2.02, 0.50), 0.55, 0.16, angle=5, facecolor=STRIPE_COLOR, edgecolor="none", zorder=6.1),
        patches.Ellipse((2.05, 0.85), 0.60, 0.18, angle=8, facecolor=STRIPE_COLOR, edgecolor="none", zorder=6.1),
        patches.Ellipse((2.02, 0.50), 0.55, 0.16, angle=-5, facecolor=STRIPE_COLOR, edgecolor="none", zorder=6.1),
    ]
    for s in stripes:
        ax.add_patch(s)
        s.set_clip_path(head_fill)

    head_outline = patches.Ellipse((0, 0.80), 4.40, 3.50, facecolor="none", edgecolor=OUTLINE_COLOR, linewidth=3, zorder=6.2)
    ax.add_patch(head_outline)

    # 6. Collar & golden bell
    cx = np.linspace(-1.02, 1.02, 50)
    cy = -1.01 + 0.27 * (cx / 1.02) ** 2
    ax.plot(cx, cy, color=OUTLINE_COLOR, linewidth=13, solid_capstyle="round", zorder=6.5)
    ax.plot(cx, cy, color=COLLAR_COLOR, linewidth=8, solid_capstyle="round", zorder=6.6)

    bell = patches.Circle((0, -1.25), 0.25, facecolor=BELL_COLOR, edgecolor=OUTLINE_COLOR, linewidth=2.5, zorder=7.0)
    ax.add_patch(bell)
    ax.add_patch(patches.Circle((0, -1.30), 0.055, facecolor=OUTLINE_COLOR, edgecolor="none", zorder=7.1))
    ax.plot([0, 0], [-1.30, -1.48], color=OUTLINE_COLOR, linewidth=2.2, solid_capstyle="round", zorder=7.1)
    ax.add_patch(patches.Circle((-0.08, -1.16), 0.045, facecolor=CREAM_COLOR, edgecolor="none", zorder=7.2))

    # 7. Rosy cheek blush
    for side in (-1, 1):
        ax.add_patch(
            patches.Ellipse(
                (side * 1.48, 0.15), 0.66, 0.32,
                facecolor=BLUSH_COLOR, edgecolor="none", alpha=0.60, zorder=7.5,
            )
        )

    # 8. Big sparkly eyes
    for side in (-1, 1):
        ex, ey = side * 0.95, 0.65
        eye = patches.Ellipse((ex, ey), 0.90, 1.00, facecolor=EYE_DARK, edgecolor="none", zorder=8.0)
        ax.add_patch(eye)

        # Warm amber crescent at the bottom of each eye
        iris = patches.Ellipse((ex, ey - 0.24), 0.64, 0.44, facecolor=EYE_IRIS, edgecolor="none", zorder=8.1)
        ax.add_patch(iris)
        iris.set_clip_path(eye)

        # Catchlights (same light-source offset for both eyes)
        ax.add_patch(patches.Circle((ex + 0.15, ey + 0.18), 0.16, facecolor="#FFFFFF", edgecolor="none", zorder=8.2))
        ax.add_patch(patches.Circle((ex - 0.16, ey - 0.15), 0.07, facecolor="#FFFFFF", edgecolor="none", zorder=8.2))

    # 9. Mouth (classic ":3" smile) & nose
    ang = np.linspace(np.pi, 2 * np.pi, 40)
    ax.plot(-0.18 + 0.18 * np.cos(ang), 0.12 + 0.12 * np.sin(ang), color=OUTLINE_COLOR, linewidth=2.6, solid_capstyle="round", zorder=9.0)
    ax.plot(0.18 + 0.18 * np.cos(ang), 0.12 + 0.12 * np.sin(ang), color=OUTLINE_COLOR, linewidth=2.6, solid_capstyle="round", zorder=9.0)
    ax.plot([0, 0], [0.12, 0.22], color=OUTLINE_COLOR, linewidth=2.6, solid_capstyle="round", zorder=9.0)

    nose = patches.Polygon(
        [(-0.13, 0.33), (0.13, 0.33), (0.0, 0.21)],
        closed=True, facecolor=PINK_COLOR, edgecolor=PINK_COLOR,
        linewidth=3.5, joinstyle="round", zorder=9.1,
    )
    ax.add_patch(nose)
    ax.add_patch(patches.Circle((-0.04, 0.31), 0.032, facecolor="#FFFFFF", edgecolor="none", zorder=9.2))

    # 10. Whiskers
    whisker_ys = [(0.36, 0.50), (0.18, 0.18), (0.00, -0.18)]
    for side in (-1, 1):
        for y0, y1 in whisker_ys:
            ax.plot(
                [side * 1.70, side * 2.72], [y0, y1],
                color=OUTLINE_COLOR, linewidth=2.2, solid_capstyle="round", zorder=9.5,
            )

    # 11. Front paws with little toe lines
    for side in (-1, 1):
        px = side * 0.62
        ax.add_patch(
            patches.Ellipse(
                (px, -2.85), 0.94, 0.62,
                facecolor=CREAM_COLOR, edgecolor=OUTLINE_COLOR, linewidth=2.8, zorder=10.0,
            )
        )
        for dx in (-0.16, 0.16):
            ax.plot([px + dx, px + dx], [-3.11, -2.93], color=OUTLINE_COLOR, linewidth=2.0, solid_capstyle="round", zorder=10.1)

    # 12. Cute floating heart & sparkles
    draw_heart(ax, 2.45, 2.35, scale=0.022, angle_deg=-15)
    draw_sparkle(ax, -2.65, 2.35, r=0.22)
    draw_sparkle(ax, 2.85, 1.45, r=0.15)

    # Final canvas settings
    ax.set_xlim(-3.8, 4.2)
    ax.set_ylim(-4.0, 4.0)
    ax.set_aspect("equal")
    ax.axis("off")

    # Uncomment to save as a high-res PNG:
    # plt.savefig("cute_kitten.png", dpi=200, facecolor=BG_COLOR)
    plt.show()


if __name__ == "__main__":
    draw_kitten()
