import matplotlib.pyplot as plt
from matplotlib.patches import Circle, Ellipse, Polygon, PathPatch
from matplotlib.path import Path


# Palette
BACKGROUND = "#fff7f1"
OUTLINE = "#4b3939"
FUR = "#d99e69"
HEAD_FUR = "#e5b07a"
FUR_DARK = "#b96f45"
CREAM = "#f8dcb3"
PINK = "#ee9ba5"
EYE_GREEN = "#91bd82"


def draw_kitten():
    fig, ax = plt.subplots(figsize=(7, 8), facecolor=BACKGROUND)
    ax.set_facecolor(BACKGROUND)
    fig.subplots_adjust(0, 0, 1, 1)

    # Soft shadow
    ax.add_patch(
        Ellipse(
            (0, -3.95),
            6.2,
            0.48,
            facecolor="#ead8ce",
            edgecolor="none",
            alpha=0.8,
            zorder=0,
        )
    )

    # Curly tail, drawn behind the body
    tail_path = Path(
        [
            (1.35, -2.40),
            (2.65, -3.65),
            (4.75, -3.15),
            (4.42, -1.58),
            (4.25, -0.55),
            (3.18, -0.58),
            (3.54, -1.27),
        ],
        [
            Path.MOVETO,
            Path.CURVE4,
            Path.CURVE4,
            Path.CURVE4,
            Path.CURVE4,
            Path.CURVE4,
            Path.CURVE4,
        ],
    )

    for color, width, zorder in [
        (OUTLINE, 31, 1),
        (FUR, 21, 2),
    ]:
        ax.add_patch(
            PathPatch(
                tail_path,
                facecolor="none",
                edgecolor=color,
                linewidth=width,
                capstyle="round",
                joinstyle="round",
                zorder=zorder,
            )
        )

    # Body
    ax.add_patch(
        Ellipse(
            (0, -1.58),
            4.25,
            4.45,
            facecolor=FUR,
            edgecolor=OUTLINE,
            linewidth=3,
            zorder=3,
        )
    )

    # Belly
    ax.add_patch(
        Ellipse(
            (0, -1.72),
            2.35,
            2.75,
            facecolor=CREAM,
            edgecolor="none",
            zorder=4,
        )
    )

    # Body stripes
    for side in (-1, 1):
        ax.plot(
            [side * 1.74, side * 1.30],
            [-0.68, -1.02],
            color=FUR_DARK,
            linewidth=5,
            solid_capstyle="round",
            zorder=5,
        )
        ax.plot(
            [side * 1.82, side * 1.30],
            [-1.26, -1.60],
            color=FUR_DARK,
            linewidth=5,
            solid_capstyle="round",
            zorder=5,
        )

    # Front paws
    for x in (-1.10, 1.10):
        ax.add_patch(
            Ellipse(
                (x, -2.55),
                1.38,
                2.35,
                facecolor=HEAD_FUR,
                edgecolor=OUTLINE,
                linewidth=2.4,
                zorder=6,
            )
        )

        # Toes
        for offset in (-0.22, 0, 0.22):
            ax.plot(
                [x + offset, x + offset],
                [-3.25, -3.49],
                color=FUR_DARK,
                linewidth=1.5,
                solid_capstyle="round",
                zorder=7,
            )

    # Ears, behind the head
    left_ear = Polygon(
        [(-1.98, 2.42), (-1.84, 4.58), (-0.18, 3.45), (-0.25, 2.28)],
        closed=True,
        facecolor=FUR,
        edgecolor=OUTLINE,
        linewidth=3,
        joinstyle="round",
        zorder=7,
    )
    right_ear = Polygon(
        [(1.98, 2.42), (1.84, 4.58), (0.18, 3.45), (0.25, 2.28)],
        closed=True,
        facecolor=FUR,
        edgecolor=OUTLINE,
        linewidth=3,
        joinstyle="round",
        zorder=7,
    )

    ax.add_patch(left_ear)
    ax.add_patch(right_ear)

    # Inner ears
    ax.add_patch(
        Polygon(
            [(-1.64, 3.15), (-1.60, 4.12), (-0.70, 3.43)],
            closed=True,
            facecolor=PINK,
            edgecolor=OUTLINE,
            linewidth=1.2,
            zorder=8,
        )
    )
    ax.add_patch(
        Polygon(
            [(1.64, 3.15), (1.60, 4.12), (0.70, 3.43)],
            closed=True,
            facecolor=PINK,
            edgecolor=OUTLINE,
            linewidth=1.2,
            zorder=8,
        )
    )

    # Head
    ax.add_patch(
        Ellipse(
            (0, 1.38),
            4.70,
            4.25,
            facecolor=HEAD_FUR,
            edgecolor=OUTLINE,
            linewidth=3,
            zorder=9,
        )
    )

    # Forehead stripes
    ax.plot(
        [0, 0],
        [3.34, 2.68],
        color=FUR_DARK,
        linewidth=5,
        solid_capstyle="round",
        zorder=10,
    )

    for side in (-1, 1):
        stripe = Path(
            [
                (side * 0.58, 3.24),
                (side * 0.72, 3.01),
                (side * 0.55, 2.78),
                (side * 0.37, 2.62),
            ],
            [Path.MOVETO, Path.CURVE4, Path.CURVE4, Path.CURVE4],
        )
        ax.add_patch(
            PathPatch(
                stripe,
                facecolor="none",
                edgecolor=FUR_DARK,
                linewidth=4,
                capstyle="round",
                zorder=10,
            )
        )

    # Blush
    for side in (-1, 1):
        ax.add_patch(
            Ellipse(
                (side * 1.56, 0.68),
                0.54,
                0.22,
                facecolor=PINK,
                edgecolor="none",
                alpha=0.40,
                zorder=11,
            )
        )

    # Muzzle / cheeks
    for x in (-0.57, 0.57):
        ax.add_patch(
            Ellipse(
                (x, 0.50),
                1.68,
                1.30,
                facecolor=CREAM,
                edgecolor="none",
                zorder=12,
            )
        )

    # Whiskers
    whiskers = [
        ((-1.05, 0.84), (-3.45, 1.17)),
        ((-1.16, 0.57), (-3.72, 0.56)),
        ((-1.08, 0.30), (-3.38, -0.08)),
        ((1.05, 0.84), (3.45, 1.17)),
        ((1.16, 0.57), (3.72, 0.56)),
        ((1.08, 0.30), (3.38, -0.08)),
    ]

    for start, end in whiskers:
        ax.plot(
            [start[0], end[0]],
            [start[1], end[1]],
            color=OUTLINE,
            linewidth=1.7,
            solid_capstyle="round",
            zorder=13,
        )

    # Eyes
    for x in (-0.82, 0.82):
        ax.add_patch(
            Ellipse(
                (x, 1.58),
                0.87,
                1.20,
                facecolor=OUTLINE,
                edgecolor="none",
                zorder=14,
            )
        )
        ax.add_patch(
            Ellipse(
                (x, 1.60),
                0.63,
                0.95,
                facecolor=EYE_GREEN,
                edgecolor="none",
                zorder=15,
            )
        )
        ax.add_patch(
            Ellipse(
                (x, 1.57),
                0.20,
                0.68,
                facecolor="#211b23",
                edgecolor="none",
                zorder=16,
            )
        )
        ax.add_patch(Circle((x - 0.16, 1.94), 0.14, color="white", zorder=17))
        ax.add_patch(Circle((x + 0.13, 1.37), 0.055, color="white", zorder=17))

    # Freckles
    for side in (-1, 1):
        for dx, dy in ((0.00, 0.13), (0.16, 0.05), (0.07, -0.07)):
            ax.add_patch(
                Circle(
                    (side * (0.63 + dx), 0.53 + dy),
                    0.035,
                    color=OUTLINE,
                    zorder=17,
                )
            )

    # Nose
    ax.add_patch(
        Polygon(
            [(-0.21, 0.80), (0.21, 0.80), (0, 0.53)],
            closed=True,
            facecolor=PINK,
            edgecolor=OUTLINE,
            linewidth=1.5,
            joinstyle="round",
            zorder=18,
        )
    )
    ax.add_patch(Circle((-0.07, 0.73), 0.025, color="#ffd9d7", zorder=19))

    # Mouth
    mouth_path = Path(
        [
            (0, 0.54),
            (-0.02, 0.35),
            (-0.30, 0.19),
            (-0.52, 0.39),
            (0, 0.54),
            (0.02, 0.35),
            (0.30, 0.19),
            (0.52, 0.39),
        ],
        [
            Path.MOVETO,
            Path.CURVE4,
            Path.CURVE4,
            Path.CURVE4,
            Path.MOVETO,
            Path.CURVE4,
            Path.CURVE4,
            Path.CURVE4,
        ],
    )
    ax.add_patch(
        PathPatch(
            mouth_path,
            facecolor="none",
            edgecolor=OUTLINE,
            linewidth=2.3,
            capstyle="round",
            zorder=19,
        )
    )

    ax.set_xlim(-5.2, 5.2)
    ax.set_ylim(-4.35, 5.15)
    ax.set_aspect("equal")
    ax.axis("off")

    fig.savefig(
        "cute_kitten.png",
        dpi=200,
        facecolor=fig.get_facecolor(),
        bbox_inches="tight",
        pad_inches=0.05,
    )
    plt.show()


if __name__ == "__main__":
    draw_kitten()
