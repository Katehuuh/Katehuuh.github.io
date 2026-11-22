import numpy as np
import matplotlib.pyplot as plt
from matplotlib.path import Path
from matplotlib.patches import Circle, Ellipse, Polygon, PathPatch


def tail_curve(ax, verts, linewidth, color, zorder):
    """Draw a thick curved tail using a cubic Bézier path."""
    path = Path(
        verts,
        [Path.MOVETO, Path.CURVE4, Path.CURVE4, Path.CURVE4]
    )
    patch = PathPatch(
        path,
        facecolor="none",
        edgecolor=color,
        linewidth=linewidth,
        zorder=zorder
    )
    patch.set_capstyle("round")
    ax.add_patch(patch)


def main():
    fig, ax = plt.subplots(figsize=(8, 8))

    # Colors
    bg = "#FFF7F2"
    fur = "#FFD9B3"
    fur_light = "#FFF1E0"
    outline = "#7C533B"
    pink = "#FFB6C1"
    nose_pink = "#FF7F9E"
    eye = "#33241A"

    fig.patch.set_facecolor(bg)
    ax.set_facecolor(bg)

    ax.set_xlim(0, 10)
    ax.set_ylim(0, 10)
    ax.set_aspect("equal")
    ax.axis("off")

    # Soft ground shadow
    ax.add_patch(
        Ellipse(
            (5, 1.05),
            6.0,
            0.8,
            facecolor="#F2DECE",
            edgecolor="none",
            alpha=0.65,
            zorder=0
        )
    )

    # Tail outline and fill
    tail_verts = [(2.8, 2.0), (1.0, 1.5), (0.3, 3.8), (2.2, 4.3)]
    tail_curve(ax, tail_verts, 17, outline, zorder=1)
    tail_curve(ax, tail_verts, 12, fur, zorder=1)

    # Body
    ax.add_patch(
        Ellipse(
            (5, 2.8),
            5.0,
            3.3,
            facecolor=fur,
            edgecolor=outline,
            linewidth=3,
            zorder=2
        )
    )

    # Belly
    ax.add_patch(
        Ellipse(
            (5, 2.35),
            2.8,
            2.0,
            facecolor=fur_light,
            edgecolor="none",
            zorder=3
        )
    )

    # Front paws + toe lines
    for x in (4.1, 5.9):
        ax.add_patch(
            Ellipse(
                (x, 1.45),
                1.15,
                0.75,
                facecolor=fur,
                edgecolor=outline,
                linewidth=2.5,
                zorder=4
            )
        )

        ax.plot(
            [x - 0.18, x - 0.18],
            [1.28, 1.56],
            color=outline,
            linewidth=1.7,
            zorder=5,
            solid_capstyle="round"
        )
        ax.plot(
            [x + 0.18, x + 0.18],
            [1.28, 1.56],
            color=outline,
            linewidth=1.7,
            zorder=5,
            solid_capstyle="round"
        )

    # Outer ears
    ax.add_patch(
        Polygon(
            [(3.15, 7.7), (2.1, 9.7), (4.55, 8.85)],
            closed=True,
            facecolor=fur,
            edgecolor=outline,
            linewidth=3,
            zorder=4
        )
    )
    ax.add_patch(
        Polygon(
            [(6.85, 7.7), (7.9, 9.7), (5.45, 8.85)],
            closed=True,
            facecolor=fur,
            edgecolor=outline,
            linewidth=3,
            zorder=4
        )
    )

    # Inner ears
    ax.add_patch(
        Polygon(
            [(3.35, 8.2), (2.7, 9.35), (4.25, 8.8)],
            closed=True,
            facecolor=pink,
            edgecolor="none",
            zorder=4
        )
    )
    ax.add_patch(
        Polygon(
            [(6.65, 8.2), (7.3, 9.35), (5.75, 8.8)],
            closed=True,
            facecolor=pink,
            edgecolor="none",
            zorder=4
        )
    )

    # Head
    ax.add_patch(
        Circle(
            (5, 6.3),
            2.45,
            facecolor=fur,
            edgecolor=outline,
            linewidth=3,
            zorder=5
        )
    )

    # Blush
    for x in (3.45, 6.55):
        ax.add_patch(
            Ellipse(
                (x, 5.8),
                0.9,
                0.5,
                facecolor=pink,
                edgecolor="none",
                alpha=0.45,
                zorder=6
            )
        )

    # Eyes with highlights
    for x in (4.05, 5.95):
        ax.add_patch(
            Circle(
                (x, 6.6),
                0.28,
                facecolor=eye,
                edgecolor="none",
                zorder=7
            )
        )
        ax.add_patch(
            Circle(
                (x - 0.09, 6.70),
                0.09,
                facecolor="white",
                edgecolor="none",
                zorder=8
            )
        )
        ax.add_patch(
            Circle(
                (x + 0.08, 6.52),
                0.045,
                facecolor="white",
                edgecolor="none",
                zorder=8
            )
        )

    # Nose
    ax.add_patch(
        Polygon(
            [(4.85, 5.98), (5.15, 5.98), (5.0, 5.76)],
            closed=True,
            facecolor=nose_pink,
            edgecolor=outline,
            linewidth=2,
            zorder=7
        )
    )

    # Mouth: two small downward arcs
    t = np.linspace(np.pi, 2 * np.pi, 200)
    for cx in (4.75, 5.25):
        ax.plot(
            cx + 0.25 * np.cos(t),
            5.76 + 0.17 * np.sin(t),
            color=outline,
            linewidth=2.5,
            zorder=7,
            solid_capstyle="round"
        )

    # Whiskers
    whiskers = [
        ([3.55, 1.8], [6.1, 6.4]),
        ([3.55, 1.65], [5.8, 5.8]),
        ([3.55, 1.8], [5.5, 5.2]),
        ([6.45, 8.2], [6.1, 6.4]),
        ([6.45, 8.35], [5.8, 5.8]),
        ([6.45, 8.2], [5.5, 5.2]),
    ]

    for xs, ys in whiskers:
        ax.plot(
            xs,
            ys,
            color=outline,
            linewidth=1.8,
            alpha=0.85,
            zorder=7,
            solid_capstyle="round"
        )

    ax.set_title("Cute Kitten", color=outline, fontsize=18, pad=10)

    fig.tight_layout()

    # Optional: save to file
    # fig.savefig("cute_kitten.png", dpi=300, facecolor=fig.get_facecolor())

    plt.show()


if __name__ == "__main__":
    main()
