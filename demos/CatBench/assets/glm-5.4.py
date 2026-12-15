import matplotlib.pyplot as plt
import matplotlib.patches as mpatches

def draw_kitten():
    fig, ax = plt.subplots(figsize=(8, 8))
    ax.set_xlim(0, 10)
    ax.set_ylim(0, 10)
    ax.set_aspect('equal')
    ax.axis('off')

    # Colors
    fur      = '#f5a94b'   # orange fur
    fur_dark = '#e8912d'   # darker fur for stripes/tail
    inner    = '#f9b8c4'   # pink inner ears
    nose_col = '#e8637a'   # pink nose
    blush    = '#f78fb3'   # rosy cheeks
    dark     = '#3b2b20'   # eyes / lines

    # ---------- Body (drawn first, behind the head) ----------
    ax.add_patch(mpatches.Ellipse((5, 2.7), 4.2, 3.0, facecolor=fur, edgecolor='none'))

    # Tail (a thick curved arc)
    ax.add_patch(mpatches.Arc((7.0, 2.6), 2.4, 2.4, theta1=-70, theta2=80,
                              color=fur_dark, lw=14, capstyle='round'))

    # Front paws
    ax.add_patch(mpatches.Ellipse((4.1, 1.45), 1.1, 0.75, facecolor='#fde8cf',
                                  edgecolor='none'))
    ax.add_patch(mpatches.Ellipse((5.9, 1.45), 1.1, 0.75, facecolor='#fde8cf',
                                  edgecolor='none'))
    # Toe lines
    for x in (3.95, 4.25, 5.75, 6.05):
        ax.plot([x, x], [1.15, 1.45], color=fur_dark, lw=1.2, alpha=0.6)

    # ---------- Ears ----------
    # Left ear
    ax.add_patch(mpatches.Polygon([(2.9, 7.0), (2.2, 9.1), (4.4, 8.1)],
                                  facecolor=fur, edgecolor='none'))
    ax.add_patch(mpatches.Polygon([(3.15, 7.35), (2.65, 8.7), (4.05, 8.0)],
                                 facecolor=inner, edgecolor='none'))
    # Right ear
    ax.add_patch(mpatches.Polygon([(7.1, 7.0), (7.8, 9.1), (5.6, 8.1)],
                                  facecolor=fur, edgecolor='none'))
    ax.add_patch(mpatches.Polygon([(6.85, 7.35), (7.35, 8.7), (5.95, 8.0)],
                                 facecolor=inner, edgecolor='none'))

    # ---------- Head ----------
    ax.add_patch(mpatches.Ellipse((5, 5.9), 5.0, 4.4, facecolor=fur, edgecolor='none'))

    # Forehead stripes
    for dx, h in [(-0.55, 0.7), (0, 0.95), (0.55, 0.7)]:
        ax.add_patch(mpatches.Ellipse((5 + dx, 8.0), 0.22, h,
                                      facecolor=fur_dark, edgecolor='none', alpha=0.85))

    # ---------- Eyes ----------
    for ex in (3.95, 6.05):
        ax.add_patch(mpatches.Ellipse((ex, 5.9), 0.62, 0.82,
                                      facecolor=dark, edgecolor='none'))
        # Shine highlights
        ax.add_patch(mpatches.Circle((ex - 0.12, 6.1), 0.13,
                                     facecolor='white', edgecolor='none'))
        ax.add_patch(mpatches.Circle((ex + 0.12, 5.72), 0.06,
                                     facecolor='white', edgecolor='none'))

    # ---------- Nose ----------
    ax.add_patch(mpatches.Polygon([(4.78, 5.05), (5.22, 5.05), (5.0, 4.78)],
                                  facecolor=nose_col, edgecolor='none'))

    # ---------- Mouth ("w" shape made of two arcs) ----------
    ax.add_patch(mpatches.Arc((4.62, 4.95), 0.75, 0.55, theta1=200, theta2=345,
                              color=dark, lw=1.8))
    ax.add_patch(mpatches.Arc((5.38, 4.95), 0.75, 0.55, theta1=195, theta2=340,
                              color=dark, lw=1.8))

    # ---------- Rossy cheeks ----------
    for cx in (3.3, 6.7):
        ax.add_patch(mpatches.Circle((cx, 5.0), 0.32, facecolor=blush,
                                     edgecolor='none', alpha=0.55))

    # ---------- Whiskers ----------
    whiskers = [
        [(3.3, 5.35), (1.9, 5.65)],
        [(3.3, 5.05), (1.8, 5.05)],
        [(3.3, 4.75), (1.9, 4.45)],
        [(6.7, 5.35), (8.1, 5.65)],
        [(6.7, 5.05), (8.2, 5.05)],
        [(6.7, 4.75), (8.1, 4.45)],
    ]
    for (x1, y1), (x2, y2) in whiskers:
        ax.plot([x1, x2], [y1, y2], color='#5a4634', lw=1.4, alpha=0.8)

    plt.title('Cute Kitten 🐱', fontsize=16)
    plt.show()

if __name__ == '__main__':
    draw_kitten()
