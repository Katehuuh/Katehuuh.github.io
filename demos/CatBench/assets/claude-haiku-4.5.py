import matplotlib.pyplot as plt
import matplotlib.patches as patches
import numpy as np
from matplotlib.patches import Circle, Polygon, Wedge, Ellipse
import math

def draw_kitten():
    fig, ax = plt.subplots(1, 1, figsize=(10, 10))
    ax.set_xlim(0, 10)
    ax.set_ylim(0, 10)
    ax.set_aspect('equal')
    ax.axis('off')
    
    # Head
    head = Circle((5, 5.5), 1.5, color='#FFB366', ec='black', linewidth=2, zorder=10)
    ax.add_patch(head)
    
    # Ears (triangles)
    left_ear = Polygon([[3.8, 7.2], [3.5, 8.2], [4.2, 7.3]], 
                       color='#FFB366', ec='black', linewidth=2, zorder=9)
    right_ear = Polygon([[6.2, 7.2], [6.5, 8.2], [5.8, 7.3]], 
                        color='#FFB366', ec='black', linewidth=2, zorder=9)
    ax.add_patch(left_ear)
    ax.add_patch(right_ear)
    
    # Inner ears (pink)
    left_inner = Polygon([[3.9, 7.3], [3.7, 8], [4.1, 7.4]], 
                         color='#FFD9B3', ec='none', zorder=11)
    right_inner = Polygon([[6.1, 7.3], [6.3, 8], [5.9, 7.4]], 
                          color='#FFD9B3', ec='none', zorder=11)
    ax.add_patch(left_inner)
    ax.add_patch(right_inner)
    
    # Eyes
    left_eye = Circle((4.3, 5.8), 0.35, color='white', ec='black', linewidth=1.5, zorder=11)
    right_eye = Circle((5.7, 5.8), 0.35, color='white', ec='black', linewidth=1.5, zorder=11)
    ax.add_patch(left_eye)
    ax.add_patch(right_eye)
    
    # Pupils (looking slightly to the right)
    left_pupil = Circle((4.35, 5.75), 0.18, color='black', zorder=12)
    right_pupil = Circle((5.75, 5.75), 0.18, color='black', zorder=12)
    ax.add_patch(left_pupil)
    ax.add_patch(right_pupil)
    
    # Eye shine (cute sparkle)
    left_shine = Circle((4.45, 5.85), 0.08, color='white', zorder=13)
    right_shine = Circle((5.85, 5.85), 0.08, color='white', zorder=13)
    ax.add_patch(left_shine)
    ax.add_patch(right_shine)
    
    # Nose (pink triangle)
    nose = Polygon([[5, 5.3], [4.9, 5.1], [5.1, 5.1]], 
                   color='#FF9999', ec='black', linewidth=1, zorder=11)
    ax.add_patch(nose)
    
    # Mouth (cute curve)
    mouth_x = np.linspace(4.6, 5.4, 100)
    mouth_y = 5 - 0.3 * (mouth_x - 5) ** 2
    ax.plot(mouth_x, mouth_y, 'k-', linewidth=2, zorder=11)
    
    # Whiskers
    whisker_length = 0.8
    for y_offset in [-0.1, 0, 0.1]:
        # Left whiskers
        ax.plot([4.3, 3.3], [5.3 + y_offset, 5.3 + y_offset], 
                'k-', linewidth=1.5, zorder=10)
        # Right whiskers
        ax.plot([5.7, 6.7], [5.3 + y_offset, 5.3 + y_offset], 
                'k-', linewidth=1.5, zorder=10)
    
    # Body
    body = Ellipse((5, 3), 1.8, 2, color='#FFB366', ec='black', 
                   linewidth=2, zorder=8)
    ax.add_patch(body)
    
    # Front left paw
    paw_fl = Ellipse((4.2, 1.8), 0.6, 0.9, color='#FFB366', ec='black', 
                     linewidth=2, zorder=8)
    ax.add_patch(paw_fl)
    
    # Front right paw
    paw_fr = Ellipse((5.8, 1.8), 0.6, 0.9, color='#FFB366', ec='black', 
                     linewidth=2, zorder=8)
    ax.add_patch(paw_fr)
    
    # Paw pads
    for paw_x in [4.2, 5.8]:
        pad = Circle((paw_x, 1.3), 0.15, color='#FFD9B3', ec='black', 
                    linewidth=1, zorder=9)
        ax.add_patch(pad)
    
    # Tail (curved)
    theta = np.linspace(0, 3*np.pi/4, 100)
    tail_x = 5.9 + 0.8 * np.cos(theta)
    tail_y = 2.5 - 0.3 * theta
    ax.plot(tail_x, tail_y, color='#FFB366', linewidth=12, zorder=5, solid_capstyle='round')
    ax.plot(tail_x, tail_y, 'k-', linewidth=2, zorder=6)
    
    # Blush (cute pink circles)
    left_blush = Circle((3.5, 5.3), 0.3, color='#FFB3D9', alpha=0.6, zorder=10)
    right_blush = Circle((6.5, 5.3), 0.3, color='#FFB3D9', alpha=0.6, zorder=10)
    ax.add_patch(left_blush)
    ax.add_patch(right_blush)
    
    plt.title('Cute Kitten 🐱', fontsize=20, fontweight='bold', pad=20)
    plt.tight_layout()
    plt.show()

if __name__ == "__main__":
    draw_kitten()
