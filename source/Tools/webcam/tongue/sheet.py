"""Contact sheets to label by eye: python -I sheet.py <keys.json: [key,...]> <out prefix> [--cols 14 --rows 15 --px 84] ; key = <part>:<i> of the pool or c<id> of Commons"""
import sys as _s, pathlib as _p; _s.path.insert(0, str(_p.Path(__file__).resolve().parent)); from paths import *
import sys, json, argparse; from pathlib import Path
import numpy as np, cv2
W = WORK; ap = argparse.ArgumentParser(); ap.add_argument('keys'); ap.add_argument('out'); ap.add_argument('--cols', type=int, default=14); ap.add_argument('--rows', type=int, default=15); ap.add_argument('--px', type=int, default=84); ap.add_argument('--trim', type=int, default=32); ap.add_argument('--folder', default='pool/faces')
a = ap.parse_args(); K = json.load(open(a.keys)); per = a.cols * a.rows; by = {}
for n, k in enumerate(K): by.setdefault(k.split(':')[0], []).append((n, int(k.split(':')[1])))
P = {}
for part, L in by.items():
    d = np.load(W / a.folder / f'{part}.npz')['crop']
    for n, i in L: P[n] = cv2.resize(d[i][a.trim:208 - a.trim, a.trim:208 - a.trim], (a.px, a.px), interpolation=cv2.INTER_AREA)
for s in range(0, len(K), per):
    m = min(per, len(K) - s); R = (m + a.cols - 1) // a.cols; H = a.px + 1; img = np.full((R * H + 12, a.cols * H + 22, 3), 255, np.uint8)
    for j in range(m): r, c = divmod(j, a.cols); img[12 + r * H:12 + r * H + a.px, 22 + c * H:22 + c * H + a.px] = P[s + j]
    for c in range(a.cols): cv2.putText(img, str(c), (22 + c * H + a.px // 2 - 6, 10), 0, 0.38, (0, 0, 200), 1)
    for r in range(R): cv2.putText(img, str(r), (2, 12 + r * H + a.px // 2), 0, 0.42, (0, 0, 200), 1)
    cv2.imwrite(f'{a.out}_{s // per}.jpg', img[:, :, ::-1], [cv2.IMWRITE_JPEG_QUALITY, 88]); print(f'{a.out}_{s // per}.jpg', m)
