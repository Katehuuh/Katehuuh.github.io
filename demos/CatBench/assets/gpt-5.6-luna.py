import matplotlib.pyplot as plt
from matplotlib.patches import Arc, Circle, Ellipse, PathPatch, Polygon
from matplotlib.path import Path


def curved_line(ax, points, color, linewidth=2, zorder=10):
    """Draw a cubic Bezier curve through four control points."""
    codes = [Path.MOVETO] + [Path.CURVE4] * (len(points) - 1)
    path = Path(points, codes)
    ax.add_patch(
        PathPatch(
            path,
            facecolor="none",
            edgecolor=color,
            linewidth=linewidth,
            capstyle="round",
            zorder=zorder,
        )
    )


def draw_kitten():
    outline = "#5B3A4A"
    fur = "#F6C7A6"
    fur_shadow = "#E7A27F"
    cream = "#FFF1DC"
    pink = "#F28E9C"
    blush = "#F59AA7"
    collar = "#E97889"
    gold = "#F6C85F"
    iris = "#75B6A6"
    background = "#FFF8F2"

    fig, ax = plt.subplots(figsize=(7, 7))
    fig.patch.set_facecolor(background)
    ax.set_facecolor(background)

    # Small background sparkles
    def sparkle(x, y, size, color):
        ax.plot(
            [x - size, x + size], [y, y],
            color=color, linewidth=2,
            solid_capstyle="round", zorder=0
        )
        ax.plot(
            [x, x], [y - size, y + size],
            color=color, linewidth=2,
            solid_capstyle="round", zorder=0
        )

    sparkle(-4.5, 3.8, 0.22, "#F2B6C1")
    sparkle(4.65, 3.45, 0.28, "#E9C46A")
    sparkle(-4.35, -1.7, 0.16, "#E9C46A")

    # Ground shadow
    ax.add_patch(
        Ellipse(
            (0, -4.55), 7.2, 0.65,
            facecolor="#EBDDD7",
            edgecolor="none",
            zorder=0,
        )
    )

    # Tail, drawn behind the body
    tail = Path(
        [
            (1.9, -2.2),
            (4.5, -2.7),
            (5.3, 0.25),
            (3.75, 1.3),
        ],
        [Path.MOVETO, Path.CURVE4, Path.CURVE4, Path.CURVE4],
    )

    ax.add_patch(
        PathPatch(
            tail,
            facecolor="none",
            edgecolor=outline,
            linewidth=34,
            capstyle="round",
            zorder=1,
        )
    )
    ax.add_patch(
        PathPatch(
            tail,
            facecolor="none",
            edgecolor=fur_shadow,
            linewidth=25,
            capstyle="round",
            zorder=1.1,
        )
    )

    # Body
    ax.add_patch(
        Ellipse(
            (0, -1.45), 4.2, 5.25,
            facecolor=fur,
            edgecolor=outline,
            linewidth=2.6,
            zorder=2,
        )
    )

    # Cream-colored belly
    ax.add_patch(
        Ellipse(
            (0, -1.9), 2.65, 3.55,
            facecolor=cream,
            edgecolor="#E6BFA8",
            linewidth=1.3,
            zorder=3,
        )
    )

    # Front paws
    for x in (-0.85, 0.85):
        ax.add_patch(
            Ellipse(
                (x, -3.55), 1.35, 1.7,
                facecolor=fur,
                edgecolor=outline,
                linewidth=2,
                zorder=4.5,
            )
        )

    # Little toe lines
    for x in (-1.08, -0.72, 0.72, 1.08):
        ax.plot(
            [x, x], [-3.95, -3.72],
            color=outline,
            linewidth=1.2,
            solid_capstyle="round",
            zorder=5,
        )

    # Ears
    left_ear = [(-2.25, 2.85), (-2.8, 5.35), (-0.55, 4.05)]
    right_ear = [(2.25, 2.85), (2.8, 5.35), (0.55, 4.05)]

    ax.add_patch(
        Polygon(
            left_ear, closed=True,
            facecolor=fur,
            edgecolor=outline,
            linewidth=2.5,
            joinstyle="round",
            zorder=4,
        )
    )
    ax.add_patch(
        Polygon(
            right_ear, closed=True,
            facecolor=fur,
            edgecolor=outline,
            linewidth=2.5,
            joinstyle="round",
            zorder=4,
        )
    )

    # Inner ears
    ax.add_patch(
        Polygon(
            [(-2.22, 3.35), (-2.48, 4.75), (-1.05, 3.98)],
            closed=True,
            facecolor=pink,
            edgecolor="#D77788",
            linewidth=1.2,
            zorder=4.2,
        )
    )
    ax.add_patch(
        Polygon(
            [(2.22, 3.35), (2.48, 4.75), (1.05, 3.98)],
            closed=True,
            facecolor=pink,
            edgecolor="#D77788",
            linewidth=1.2,
            zorder=4.2,
        )
    )

    # Collar
    ax.add_patch(
        Arc(
            (0, -0.58), 3.8, 1.7,
            theta1=200, theta2=340,
            edgecolor=outline,
            linewidth=9,
            zorder=5,
        )
    )
    ax.add_patch(
        Arc(
            (0, -0.58), 3.8, 1.7,
            theta1=200, theta2=340,
            edgecolor=collar,
            linewidth=5,
            zorder=5.1,
        )
    )

    # Bell
    ax.add_patch(
        Circle(
            (0, -1.35), 0.29,
            facecolor=gold,
            edgecolor=outline,
            linewidth=1.6,
            zorder=5.3,
        )
    )
    ax.add_patch(
        Circle(
            (-0.09, -1.44), 0.06,
            facecolor="#FFF4B5",
            edgecolor="none",
            zorder=5.4,
        )
    )

    # Head
    ax.add_patch(
        Ellipse(
            (0, 1.45), 5.5, 4.4,
            facecolor=fur,
            edgecolor=outline,
            linewidth=2.7,
            zorder=6,
        )
    )

    # Soft forehead highlight
    ax.add_patch(
        Ellipse(
            (0, 2.85), 1.7, 0.48,
            facecolor="#FFDCC3",
            edgecolor="none",
            alpha=0.45,
            zorder=6.5,
        )
    )

    # Blushing cheeks
    for x in (-1.75, 1.75):
        ax.add_patch(
            Ellipse(
                (x, 0.28), 0.7, 0.34,
                facecolor=blush,
                edgecolor="none",
                alpha=0.42,
                zorder=7,
            )
        )

    # Eyes
    for x in (-1.15, 1.15):
        ax.add_patch(
            Ellipse(
                (x, 1.68), 1.08, 1.4,
                facecolor="#FFFDF8",
                edgecolor=outline,
                linewidth=2,
                zorder=8,
            )
        )
        ax.add_patch(
            Ellipse(
                (x, 1.6), 0.64, 0.94,
                facecolor=iris,
                edgecolor=outline,
                linewidth=1,
                zorder=8.1,
            )
        )
        ax.add_patch(
            Ellipse(
                (x, 1.58), 0.19, 0.7,
                facecolor=outline,
                edgecolor="none",
                zorder=8.2,
            )
        )
        ax.add_patch(
            Circle(
                (x - 0.13, 1.88), 0.12,
                facecolor="white",
                edgecolor="none",
                zorder=8.3,
            )
        )
        ax.add_patch(
            Circle(
                (x + 0.1, 1.4), 0.05,
                facecolor="white",
                edgecolor="none",
                zorder=8.3,
            )
        )

    # Eyelashes
    for side in (-1, 1):
        ax.plot(
            [side * 1.58, side * 1.86],
            [2.25, 2.4],
            color=outline,
            linewidth=1.8,
            solid_capstyle="round",
            zorder=9,
        )
        ax.plot(
            [side * 1.63, side * 1.9],
            [2.12, 2.22],
            color=outline,
            linewidth=1.6,
            solid_capstyle="round",
            zorder=9,
        )

    # Muzzle
    ax.add_patch(
        Ellipse(
            (-0.48, 0.16), 1.38, 0.9,
            facecolor=cream,
            edgecolor="#E3B9A3",
            linewidth=1.1,
            zorder=9,
        )
    )
    ax.add_patch(
        Ellipse(
            (0.48, 0.16), 1.38, 0.9,
            facecolor=cream,
            edgecolor="#E3B9A3",
            linewidth=1.1,
            zorder=9,
        )
    )

    # Nose
    ax.add_patch(
        Polygon(
            [(-0.23, 0.49), (0, 0.27), (0.23, 0.49)],
            closed=True,
            facecolor=pink,
            edgecolor=outline,
            linewidth=1.3,
            joinstyle="round",
            zorder=10,
        )
    )
    ax.add_patch(
        Ellipse(
            (-0.07, 0.43), 0.08, 0.05,
            facecolor="#FFC4C8",
            edgecolor="none",
            zorder=10.1,
        )
    )

    # Mouth
    curved_line(
        ax,
        [(0, 0.29), (-0.02, 0.13), (-0.24, 0.06), (-0.42, -0.1)],
        outline,
        linewidth=1.8,
        zorder=10,
    )
    curved_line(
        ax,
        [(0, 0.29), (0.02, 0.13), (0.24, 0.06), (0.42, -0.1)],
        outline,
        linewidth=1.8,
        zorder=10,
    )

    # Whiskers
    whiskers = [
        ((-0.95, 0.32), (-3.55, 0.7)),
        ((-1.0, 0.12), (-3.8, 0.18)),
        ((-0.95, -0.08), (-3.55, -0.4)),
        ((0.95, 0.32), (3.55, 0.7)),
        ((1.0, 0.12), (3.8, 0.18)),
        ((0.95, -0.08), (3.55, -0.4)),
    ]

    for start, end in whiskers:
        ax.plot(
            [start[0], end[0]],
            [start[1], end[1]],
            color=outline,
            linewidth=1.4,
            alpha=0.82,
            solid_capstyle="round",
            zorder=10,
        )

    ax.set_xlim(-6, 6)
    ax.set_ylim(-6, 6)
    ax.set_aspect("equal")
    ax.axis("off")
    plt.tight_layout(pad=0)

    return fig, ax


if __name__ == "__main__":
    draw_kitten()
    plt.show()
