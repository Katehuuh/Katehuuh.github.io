"""A sheet of mouth pictures from mouth_data.py's npz (the 96 x 96 square, shrunk), each with its frame index, to label tongue frames by eye
(Docs/CYCLE6.md, Webcam tongue and lips). Optionally a value under each (e.g. the tongue check's control) from a .npy aligned to the frames.
  python -I Tools/webcam/mouth_sheet.py <data.npz> <out.jpg> [--every 3] [--cols 12] [--px 64] [--first 0] [--last -1] [--values v.npy]"""
import argparse
import numpy as np
from PIL import Image, ImageDraw

ap = argparse.ArgumentParser(); ap.add_argument('npz'); ap.add_argument('out')
ap.add_argument('--every', type=int, default=3); ap.add_argument('--cols', type=int, default=12); ap.add_argument('--px', type=int, default=64)
ap.add_argument('--first', type=int, default=0); ap.add_argument('--last', type=int, default=-1); ap.add_argument('--values', default='')
ap.add_argument('--key', default='big')
a = ap.parse_args()
d = np.load(a.npz)
big = d[a.key]; n = len(big)
last = n if a.last < 0 else min(n, a.last + 1)
idx = list(range(a.first, last, a.every))
vals = np.load(a.values) if a.values else None
rows = (len(idx) + a.cols - 1) // a.cols
cell = a.px + 12
img = Image.new('RGB', (a.cols * a.px, rows * cell), (40, 40, 40))
dr = ImageDraw.Draw(img)
for k, i in enumerate(idx):
    x, y = (k % a.cols) * a.px, (k // a.cols) * cell
    img.paste(Image.fromarray(big[i]).resize((a.px, a.px), Image.BILINEAR), (x, y))
    t = str(i) if vals is None else f'{i}:{vals[i]:.2f}'
    dr.text((x + 2, y + a.px), t, fill=(255, 255, 0))
img.save(a.out, quality=88)
print(a.out, len(idx), 'pictures', img.size)
