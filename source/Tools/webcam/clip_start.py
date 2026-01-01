"""Finds the frame where a recorded face clip starts (clip time 0): the mouth's opening from the landmarks of face_offline.py against the
clip's jawOpen curve (mwh.clipcsv). Docs/CYCLE4.md, Face details.
  python -I Tools/webcam/clip_start.py <landmarks.npz> <clip.csv>"""
import sys, csv
import numpy as np
d = np.load(sys.argv[1]); L = d['lm']; fr = d['frame']
r = csv.reader(open(sys.argv[2])); head = next(r); D = np.array([[float(x) for x in row] for row in r])
jaw = D[:, head.index('ctrl_expressions_jawopen')]; t = D[:, 1]
print('row 0 max |control|', np.abs(D[0, 2:]).max().round(3), 'clip length s', t[-1])
e = np.hypot(*(L[:, 838 + 56] - L[:, 838 + 86]).T)
op = np.hypot(*(L[:, 838 + 42] - L[:, 838 + 14]).T) / e
ok = ~np.isnan(op)
print('tracked', ok.sum(), 'of', len(op), 'eye px median', np.nanmedian(e).round(1))
op = np.where(ok, op, np.nanmedian(op))
ref = np.interp(np.arange(0, t[-1], 1 / 30), t, jaw)
best = (-2, 0)
for f0 in range(0, len(op) - len(ref)):
    seg = op[f0:f0 + len(ref)]
    c = np.corrcoef(seg, ref)[0, 1]
    if c > best[0]: best = (c, f0)
print('clip starts at frame', best[1], 'r', round(best[0], 3), 'frames per clip', len(ref))

