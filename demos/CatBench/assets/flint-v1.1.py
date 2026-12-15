import matplotlib.pyplot as plt
from matplotlib.patches import Circle, Polygon


def add_circle(ax, center, radius, color, **kwargs):
    ax.add_patch(Circle(center=center, radius=radius, facecolor=color, edgecolor='none', **kwargs))


def add_polygon(ax, vertices, color, **kwargs):
    ax.add_patch(Polygon(vertices=vertices, closed=True, facecolor=color, edgecolor='none', **kwargs))


def add_line(ax, x1, y1, x2, y2, color, linewidth=1.5, **kwargs):
    ax.plot([x1, x2], [y1, y2], color=color, linewidth=linewidth, **kwargs)


def draw_kitten(ax):
    # Head
    add_circle(ax, (0, 0), 2.2, '#ffe5ec')

    # Ears
    add_polygon(ax, [(-1.9, 1.1), (-0.5, 1.1), (-1.3, 2.4)], '#ffb3c6')
    add_polygon(ax, [(0.5, 1.1), (1.9, 1.1), (1.3, 2.4)], '#ffb3c6')

    # Inner ears
    add_polygon(ax, [(-1.7, 1.35), (-0.7, 1.35), (-1.25, 1.95)], '#ff8fab')
    add_polygon(ax, [(0.7, 1.35), (1.7, 1.35), (1.25, 1.95)], '#ff8fab')

    # Eyes
    add_circle(ax, (-0.7, 0.5), 0.32, '#4a4a4a')
    add_circle(ax, (0.7, 0.5), 0.32, '#4a4a4a')
    add_circle(ax, (-0.8, 0.62), 0.09, 'white')
    add_circle(ax, (0.8, 0.62), 0.09, 'white')

    # Blush
    add_circle(ax, (-1.5, -1.0), 0.4, '#ff8fab', alpha=0.5)
    add_circle(ax, (1.5, -1.0), 0.4, '#ff8fab', alpha=0.5)

    # Nose and mouth
    add_polygon(ax, [(-0.2, -0.1), (0.2, -0.1), (0, -0.5)], '#ff5d8f')
    add_line(ax, -0.2, -0.1, -0.55, -0.65, '#4a4a4a')
    add_line(ax, 0.2, -0.1, 0.55, -0.65, '#4a4a4a')

    # Whiskers
    add_line(ax, -1.55, 0.7, -2.95, 1.0, '#b0b0b0', linewidth=1.0)
    add_line(ax, -1.6, 0.1, -2.95, 0.1, '#b0b0b0', linewidth=1.0)
    add_line(ax, -1.55, -0.5, -2.95, -0.9, '#b0b0b0', linewidth=1.0)
    add_line(ax, 1.55, 0.7, 2.95, 1.0, '#b0b0b0', linewidth=1.0)
    add_line(ax, 1.6, 0.1, 2.95, 0.1, '#b0b0b0', linewidth=1.0)
    add_line(ax, 1.55, -0.5, 2.95, -0.9, '#b0b0b0', linewidth=1.0)

    # Paws
    add_circle(ax, (-0.9, -2.4), 0.55, '#ffb6c1')
    add_circle(ax, (0.9, -2.4), 0.55, '#ffb6c1')


def main():
    fig, ax = plt.subplots(figsize=(6, 6))
    ax.set_xlim(-4, 4)
    ax.set_ylim(-4, 4)
    ax.set_aspect('equal')
    ax.axis('off')
    draw_kitten(ax)
    ax.set_title('Cute Kitten')
    plt.show()


if __name__ == '__main__':
    main()
