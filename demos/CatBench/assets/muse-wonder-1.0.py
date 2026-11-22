import matplotlib.pyplot as plt
from matplotlib.patches import Circle, Ellipse, Polygon, Arc


def draw_kitten():
    fig, ax = plt.subplots(figsize=(8, 8))
    fig.patch.set_facecolor("#FFF6F0")
    ax.set_facecolor("#FFF6F0")

    ax.set_xlim(0, 10)
    ax.set_ylim(0, 10)
    ax.set_aspect("equal")
    ax.axis("off")

    outline = "#E0892F"
    fur = "#FFC078"
    cream = "#FFF1DC"
    pink = "#FFA8B5"
    dark_pink = "#FF7B93"

    # Shadow
    ax.add_patch(Ellipse((5, 1.0), 6, 1, facecolor="black", alpha=0.07, zorder=0))

    # Tail
    ax.add_patch(Ellipse((7.4, 2.2), 2.6, 0.9, angle=35,
                         facecolor=fur, edgecolor=outline, linewidth=2, zorder=1))

    # Ears (drawn before the head so their bases are hidden)
    ax.add_patch(Polygon([(3.3, 7.9), (3.1, 9.7), (5.0, 8.3)], closed=True,
                         facecolor=fur, edgecolor=outline, linewidth=2, zorder=2))
    ax.add_patch(Polygon([(6.7, 7.9), (6.9, 9.7), (5.0, 8.3)], closed=True,
                         facecolor=fur, edgecolor=outline, linewidth=2, zorder=2))

    # Body & belly
    ax.add_patch(Ellipse((5, 3.0), 4.0, 3.4,
                         facecolor=fur, edgecolor=outline, linewidth=2, zorder=2))
    ax.add_patch(Ellipse((5, 2.6), 2.2, 2.0, facecolor=cream, zorder=3))

    # Head
    ax.add_patch(Circle((5, 6.3), 2.2,
                        facecolor=fur, edgecolor=outline, linewidth=2, zorder=4))

    # Inner ears
    ax.add_patch(Polygon([(3.7, 8.0), (3.6, 9.1), (4.6, 8.3)], closed=True,
                         facecolor=pink, zorder=5))
    ax.add_patch(Polygon([(6.3, 8.0), (6.4, 9.1), (5.4, 8.3)], closed=True,
                         facecolor=pink, zorder=5))

    # Forehead stripes
    for x, y_top in [(4.5, 8.15), (5.0, 8.35), (5.5, 8.15)]:
        ax.plot([x, x], [y_top - 0.3, y_top], color="#ED933F", lw=6,
                solid_capstyle="round", zorder=5)

    # Eyes
    for cx in (4.25, 5.75):
        ax.add_patch(Ellipse((cx, 6.5), 0.65, 0.85, facecolor="#33272A", zorder=6))
        # sparkly highlights
        ax.add_patch(Circle((cx - 0.13, 6.68), 0.13, facecolor="white", zorder=7))
        ax.add_patch(Circle((cx + 0.13, 6.32), 0.07, facecolor="white", zorder=7))

    # Blush
    for cx in (3.35, 6.65):
        ax.add_patch(Ellipse((cx, 5.75), 0.85, 0.45,
                             facecolor="#FF9FB0", alpha=0.55, zorder=6))

    # Nose
    ax.add_patch(Ellipse((5, 5.85), 0.55, 0.38, facecolor=dark_pink, zorder=7))
    ax.add_patch(Circle((4.92, 5.92), 0.06, facecolor="white", alpha=0.8, zorder=8))

    # Mouth (two little arcs = "w" shape)
    for cx in (4.8, 5.2):
        ax.add_patch(Arc((cx, 5.68), 0.4, 0.3, theta1=180, theta2=360,
                         edgecolor="#33272A", linewidth=2, zorder=7))

    # Whiskers
    whiskers = [
        ((3.0, 6.0), (1.5, 6.25)), ((3.0, 5.7), (1.5, 5.7)), ((3.0, 5.4), (1.6, 5.15)),
        ((7.0, 6.0), (8.5, 6.25)), ((7.0, 5.7), (8.5, 5.7)), ((7.0, 5.4), (8.4, 5.15)),
    ]
    for (x1, y1), (x2, y2) in whiskers:
        ax.plot([x1, x2], [y1, y2], color="#B08968", lw=1.5, alpha=0.7,
                solid_capstyle="round", zorder=6)

    # Paws
    for cx in (3.8, 6.2):
        ax.add_patch(Ellipse((cx, 1.5), 1.3, 0.7,
                             facecolor=cream, edgecolor=outline, linewidth=2, zorder=5))
        for dx in (-0.2, 0.2):  # little toes
            ax.plot([cx + dx, cx + dx], [1.45, 1.7], color=outline, lw=1.5,
                    solid_capstyle="round", zorder=6)

    # Bow on the right ear
    ax.add_patch(Ellipse((6.45, 8.7), 0.65, 0.4, angle=30,
                         facecolor=dark_pink, edgecolor="#E55D7F", linewidth=1.5, zorder=8))
    ax.add_patch(Ellipse((7.05, 8.7), 0.65, 0.4, angle=-30,
                         facecolor=dark_pink, edgecolor="#E55D7F", linewidth=1.5, zorder=8))
    ax.add_patch(Circle((6.75, 8.7), 0.14, facecolor="#E55D7F", zorder=9))

    # Floating hearts
    for x, y, s, r in [(1.4, 8.8, 24, -15), (8.6, 7.2, 20, 12), (8.3, 9.2, 16, -8)]:
        ax.text(x, y, "♥", fontsize=s, color="#FF8FAB",
                ha="center", va="center", alpha=0.8, rotation=r)

    ax.text(5, 0.35, "m e o w  ♥", fontsize=16, ha="center",
            color="#A66A2E", weight="bold")

    plt.tight_layout()
    plt.savefig("cute_kitten.png", dpi=300, bbox_inches="tight")
    plt.show()


if __name__ == "__main__":
    draw_kitten()
