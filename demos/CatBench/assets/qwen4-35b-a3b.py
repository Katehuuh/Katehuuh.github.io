import matplotlib.pyplot as plt
import matplotlib.patches as patches
import numpy as np

def draw_kitten():
    fig, ax = plt.subplots(figsize=(6, 6))
    ax.set_aspect('equal')
    ax.set_xlim(-3, 3)
    ax.set_ylim(-3, 3)
    ax.axis('off')

    # Colors
    fur_color = '#FFB6C1'
    inner_ear_color = '#FFC0CB'
    eye_color = '#000000'
    nose_color = '#FF69B4'
    whisker_color = '#333333'

    # Head (circle)
    head = patches.Circle((0, 0), radius=2, facecolor=fur_color, edgecolor='#FFA0AD', linewidth=2)
    ax.add_patch(head)

    # Ears (triangles)
    left_ear_outer = patches.Polygon([[-1.5, 1.5], [-1, 2.5], [-0.5, 1.8]],
                                      facecolor=fur_color, edgecolor='#FFA0AD', linewidth=2)
    right_ear_outer = patches.Polygon([[1.5, 1.5], [1, 2.5], [0.5, 1.8]],
                                       facecolor=fur_color, edgecolor='#FFA0AD', linewidth=2)
    ax.add_patch(left_ear_outer)
    ax.add_patch(right_ear_outer)

    # Inner ears
    left_ear_inner = patches.Polygon([[-1.3, 1.6], [-1, 2.3], [-0.7, 1.8]],
                                      facecolor=inner_ear_color, edgecolor='none')
    right_ear_inner = patches.Polygon([[1.3, 1.6], [1, 2.3], [0.7, 1.8]],
                                       facecolor=inner_ear_color, edgecolor='none')
    ax.add_patch(left_ear_inner)
    ax.add_patch(right_ear_inner)

    # Eyes (large ovals for cuteness)
    left_eye = patches.Ellipse((-0.7, 0.3), width=0.5, height=0.7,
                                facecolor=eye_color, edgecolor='none')
    right_eye = patches.Ellipse((0.7, 0.3), width=0.5, height=0.7,
                                 facecolor=eye_color, edgecolor='none')
    ax.add_patch(left_eye)
    ax.add_patch(right_eye)

    # Eye shine (small white circles)
    left_shine = patches.Circle((-0.6, 0.45), radius=0.08, facecolor='white', edgecolor='none')
    right_shine = patches.Circle((0.8, 0.45), radius=0.08, facecolor='white', edgecolor='none')
    ax.add_patch(left_shine)
    ax.add_patch(right_shine)

    # Nose (triangle)
    nose = patches.Polygon([[0, -0.2], [-0.15, -0.35], [0.15, -0.35]],
                           facecolor=nose_color, edgecolor='none')
    ax.add_patch(nose)

    # Mouth (curved lines)
    theta = np.linspace(0, np.pi, 50)
    mouth_x_left = 0.3 * np.cos(theta) - 0.15
    mouth_y_left = -0.5 - 0.15 * np.sin(theta)
    ax.plot(mouth_x_left, mouth_y_left, color=whisker_color, linewidth=1.5)

    mouth_x_right = -0.3 * np.cos(theta) + 0.15
    mouth_y_right = -0.5 - 0.15 * np.sin(theta)
    ax.plot(mouth_x_right, mouth_y_right, color=whisker_color, linewidth=1.5)

    # Whiskers
    whisker_offsets = [(-0.3, -0.2), (-0.2, -0.4), (-0.1, -0.6)]
    for offset in whisker_offsets:
        ax.plot([-2.5, -0.8], [offset[1], offset[0]], color=whisker_color, linewidth=1)
        ax.plot([2.5, 0.8], [offset[1], offset[0]], color=whisker_color, linewidth=1)

    # Blush on cheeks
    left_blush = patches.Ellipse((-1.2, -0.3), width=0.4, height=0.25,
                                  facecolor='#FFB6C1', alpha=0.6, edgecolor='none')
    right_blush = patches.Ellipse((1.2, -0.3), width=0.4, height=0.25,
                                   facecolor='#FFB6C1', alpha=0.6, edgecolor='none')
    ax.add_patch(left_blush)
    ax.add_patch(right_blush)

    plt.tight_layout()
    plt.show()

if __name__ == "__main__":
    draw_kitten()
