import numpy as np
import matplotlib.pyplot as plt
from matplotlib.patches import Arc, Circle, Ellipse, Polygon

# Colour palette
FUR = "#FFC987"
FUR_DARK = "#F2A65A"
CREAM = "#FFF3D6"
OUTLINE = "#D98E4A"
PINK = "#FF8FAB"
PINK_DARK = "#FF5D8F"
PINK_LIGHT = "#FFB3C1"
BROWN = "#6B3F22"


def draw_eye(ax, x, y):
    """Draw one large eye with sparkle highlights and lashes."""
    side = -1 if x < 0 else 1

    # Eyelashes
    ax.plot(
        [x + side * 0.28, x + side * 0.50],
        [y + 0.30, y + 0.42],
        color=BROWN,
        lw=2.2,
        solid_capstyle="round",
        zorder=12,
    )
    ax.plot(
        [x + side * 0.14, x + side * 0.27],
        [y + 0.44, y + 0.62],
        color=BROWN,
        lw=2.2,
        solid_capstyle="round",
        zorder=12,
    )

    # Main eye
    ax.add_patch(
        Ellipse(
            (x, y),
            width=0.62,
            height=0.95,
            facecolor="#2B2118",
            edgecolor="none",
            zorder=11,
        )
    )

    # Highlights
    ax.add_patch(
        Circle(
            (x - 0.12, y + 0.22),
            radius=0.15,
            facecolor="white",
            edgecolor="none",
            zorder=12,
        )
    )
    ax.add_patch(
        Circle(
            (x + 0.10, y - 0.20),
            radius=0.07,
            facecolor="white",
            edgecolor="none",
            alpha=0.9,
            zorder=12,
        )
    )


def draw_whiskers(ax, side):
    """Draw three whiskers on one side of the face."""
    start_x = side * 1.02
    start_y = 0.85

    for angle_deg, length in [(-12, 1.65), (0, 1.85), (12, 1.65)]:
        angle = np.deg2rad(angle_deg)
        end_x = start_x + side * length * np.cos(angle)
        end_y = start_y + length * np.sin(angle)

        ax.plot(
            [start_x, end_x],
            [start_y, end_y],
            color=BROWN,
            lw=1.8,
            alpha=0.85,
            solid_capstyle="round",
            zorder=12,
        )


def draw_ear(ax, outer_points, inner_points):
    """Draw an ear with a pink inner section."""
    ax.add_patch(
        Polygon(
            outer_points,
            closed=True,
            facecolor=FUR,
            edgecolor=OUTLINE,
            lw=2.2,
            joinstyle="round",
            zorder=3,
        )
    )
    ax.add_patch(
        Polygon(
            inner_points,
            closed=True,
            facecolor=PINK_LIGHT,
            edgecolor="none",
            zorder=4,
        )
    )


def main():
    fig, ax = plt.subplots(figsize=(8, 8))
    fig.patch.set_facecolor("#FFF7FB")
    ax.set_facecolor("#FFF7FB")
    ax.set_xlim(-5, 5)
    ax.set_ylim(-5, 5)
    ax.set_aspect("equal")
    ax.axis("off")

    # Decorative background dots
    decorations = [
        (-3.9, 3.7, 0.16, "#FFB3C1"),
        (-4.2, 1.6, 0.11, "#FFD6A5"),
        (4.1, 3.8, 0.15, "#FFD6A5"),
        (4.3, 1.4, 0.11, "#FFB3C1"),
        (-3.8, -2.6, 0.13, "#FFD6A5"),
        (4.0, -3.4, 0.16, "#FFB3C1"),
    ]

    for x, y, radius, color in decorations:
        ax.add_patch(
            Circle(
                (x, y),
                radius=radius,
                facecolor=color,
                edgecolor="none",
                alpha=0.85,
                zorder=0,
            )
        )

    ax.text(
        -3.85, 3.05, "♥",
        fontsize=26,
        color=PINK,
        ha="center",
        va="center",
        zorder=0,
    )
    ax.text(
        3.9, 3.05, "♥",
        fontsize=26,
        color=PINK_DARK,
        ha="center",
        va="center",
        zorder=0,
    )

    # Ground and soft shadow
    ax.add_patch(
        Ellipse(
            (0, -3.85),
            width=7.0,
            height=1.0,
            facecolor="#DFF3E4",
            edgecolor="none",
            zorder=0,
        )
    )
    ax.add_patch(
        Ellipse(
            (0, -3.65),
            width=5.2,
            height=0.65,
            facecolor="#000000",
            edgecolor="none",
            alpha=0.07,
            zorder=1,
        )
    )

    # Curved tail using a cubic Bézier curve
    t = np.linspace(0, 1, 120)
    p0 = np.array([1.35, -2.25])
    p1 = np.array([3.35, -2.95])
    p2 = np.array([4.15, -0.85])
    p3 = np.array([3.55, 0.75])

    tail_x = (
        (1 - t) ** 3 * p0[0]
        + 3 * (1 - t) ** 2 * t * p1[0]
        + 3 * (1 - t) * t ** 2 * p2[0]
        + t ** 3 * p3[0]
    )
    tail_y = (
        (1 - t) ** 3 * p0[1]
        + 3 * (1 - t) ** 2 * t * p1[1]
        + 3 * (1 - t) * t ** 2 * p2[1]
        + t ** 3 * p3[1]
    )

    ax.plot(
        tail_x, tail_y,
        color=OUTLINE,
        lw=30,
        solid_capstyle="round",
        zorder=1,
    )
    ax.plot(
        tail_x, tail_y,
        color=FUR,
        lw=23,
        solid_capstyle="round",
        zorder=2,
    )
    ax.plot(
        tail_x[82:92], tail_y[82:92],
        color=FUR_DARK,
        lw=23,
        solid_capstyle="round",
        zorder=2,
    )

    # Ears
    draw_ear(
        ax,
        [(-2.15, 2.70), (-2.35, 4.45), (-0.55, 3.45)],
        [(-2.02, 3.02), (-2.17, 4.02), (-1.02, 3.42)],
    )
    draw_ear(
        ax,
        [(2.15, 2.70), (2.35, 4.45), (0.55, 3.45)],
        [(2.02, 3.02), (2.17, 4.02), (1.02, 3.42)],
    )

    # Body and belly
    ax.add_patch(
        Ellipse(
            (0, -1.70),
            width=4.4,
            height=3.6,
            facecolor=FUR,
            edgecolor=OUTLINE,
            lw=2.2,
            zorder=5,
        )
    )
    ax.add_patch(
        Ellipse(
            (0, -2.05),
            width=2.45,
            height=2.55,
            facecolor=CREAM,
            edgecolor="none",
            zorder=6,
        )
    )

    # Body stripes
    body_stripes = [
        ((-1.92, -1.02), (-1.55, -1.25)),
        ((-2.02, -1.78), (-1.62, -1.92)),
        ((1.92, -1.02), (1.55, -1.25)),
        ((2.02, -1.78), (1.62, -1.92)),
    ]

    for (x0, y0), (x1, y1) in body_stripes:
        ax.plot(
            [x0, x1],
            [y0, y1],
            color=FUR_DARK,
            lw=7,
            solid_capstyle="round",
            alpha=0.95,
            zorder=7,
        )

    # Front paws
    for x in (-1.05, 1.05):
        ax.add_patch(
            Ellipse(
                (x, -3.38),
                width=1.45,
                height=0.78,
                facecolor=FUR,
                edgecolor=OUTLINE,
                lw=2.2,
                zorder=8,
            )
        )

        for dx in (-0.24, 0.24):
            ax.plot(
                [x + dx, x + dx],
                [-3.58, -3.32],
                color=BROWN,
                lw=1.8,
                solid_capstyle="round",
                zorder=9,
            )

    # Head
    ax.add_patch(
        Circle(
            (0, 1.40),
            radius=2.30,
            facecolor=FUR,
            edgecolor=OUTLINE,
            lw=2.4,
            zorder=9,
        )
    )

    # Stripes on top of the head
    head_stripes = [
        (-0.65, 3.45, -0.65, 3.00),
        (0.00, 3.60, 0.00, 3.10),
        (0.65, 3.45, 0.65, 3.00),
    ]

    for x0, y0, x1, y1 in head_stripes:
        ax.plot(
            [x0, x1],
            [y0, y1],
            color=FUR_DARK,
            lw=7,
            solid_capstyle="round",
            alpha=0.95,
            zorder=10,
        )

    # Muzzle
    ax.add_patch(
        Ellipse(
            (0, 0.68),
            width=2.05,
            height=1.30,
            facecolor=CREAM,
            edgecolor="none",
            zorder=10,
        )
    )

    # Blush
    for x in (-1.52, 1.52):
        ax.add_patch(
            Ellipse(
                (x, 0.82),
                width=0.78,
                height=0.46,
                facecolor=PINK,
                edgecolor="none",
                alpha=0.55,
                zorder=10,
            )
        )

    # Eyes
    draw_eye(ax, -0.95, 1.65)
    draw_eye(ax, 0.95, 1.65)

    # Nose
    ax.add_patch(
        Ellipse(
            (0, 1.02),
            width=0.48,
            height=0.27,
            facecolor=PINK_DARK,
            edgecolor="#D6336C",
            lw=1.2,
            zorder=12,
        )
    )

    # Cute cat mouth
    ax.plot(
        [0, 0],
        [0.88, 0.68],
        color=BROWN,
        lw=2.2,
        solid_capstyle="round",
        zorder=12,
    )

    for cx in (-0.20, 0.20):
        ax.add_patch(
            Arc(
                (cx, 0.66),
                width=0.42,
                height=0.36,
                theta1=180,
                theta2=360,
                edgecolor=BROWN,
                lw=2.2,
                zorder=12,
            )
        )

    # Whiskers
    draw_whiskers(ax, -1)
    draw_whiskers(ax, 1)

    # Bow beside the right ear
    ax.add_patch(
        Polygon(
            [(1.82, 3.28), (1.12, 3.62), (1.18, 2.94)],
            closed=True,
            facecolor=PINK_DARK,
            edgecolor="#D6336C",
            lw=1.5,
            joinstyle="round",
            zorder=12,
        )
    )
    ax.add_patch(
        Polygon(
            [(1.82, 3.28), (2.52, 3.62), (2.46, 2.94)],
            closed=True,
            facecolor=PINK_DARK,
            edgecolor="#D6336C",
            lw=1.5,
            joinstyle="round",
            zorder=12,
        )
    )
    ax.add_patch(
        Circle(
            (1.82, 3.28),
            radius=0.21,
            facecolor="#FF477E",
            edgecolor="#D6336C",
            lw=1.5,
            zorder=13,
        )
    )

    # Title
    ax.text(
        0, 4.78, "Meow!",
        fontsize=26,
        fontweight="bold",
        color="#C96F2E",
        ha="center",
        va="center",
        zorder=13,
    )

    plt.tight_layout()
    plt.savefig(
        "kitten.png",
        dpi=300,
        bbox_inches="tight",
        facecolor=fig.get_facecolor(),
    )
    plt.show()


if __name__ == "__main__":
    main()
