"""Blinks caught: the clip's blinks (eyeBlinkL over 0.5, each run of frames one blink) against the solved frames in them, with analyze_gt.py's
alignment. A blink counts as caught when a solved frame inside it has the control over 0.5.
  python -I Tools/webcam/blink_catch.py <console.log> <alignment.json> <clip.csv> --names <webcam_tables.json> [--loop 1812] [--lead 15]"""
import argparse, csv, json
import numpy as np
ap = argparse.ArgumentParser(); ap.add_argument('log'); ap.add_argument('align'); ap.add_argument('clip'); ap.add_argument('--names', required=True)
ap.add_argument('--loop', type=int, default=1812); ap.add_argument('--lead', type=float, default=15); ap.add_argument('--fps', type=float, default=30)
ap.add_argument('--control', default='CTRL_expressions_eyeBlinkL')
a = ap.parse_args()
al = json.load(open(a.align)); names = json.load(open(a.names))['raw_names']; ci = names.index(a.control)
r = csv.reader(open(a.clip)); head = next(r); D = np.array([[float(x) for x in row] for row in r]); t = D[:, 1]; y = D[:, head.index(a.control.lower())]
runs, s = [], None
for i, v in enumerate(y > 0.5):
    if v and s is None: s = i
    if not v and s is not None: runs.append((t[s], t[i - 1])); s = None
cap, val = [], []
for line in open(a.log, encoding='utf-8', errors='replace'):
    at = line.find('WEBCAM F {')
    if at < 0: continue
    f = json.loads(line[at + 9:])
    if f.get('calib'): continue
    cap.append(f['cap'] / 1000); val.append(f['c'][ci])
cap, val = np.array(cap), np.array(val)
v = ((cap - al['start'] - al['delay_ms'] / 1000) / al['scale']) % (a.loop / a.fps) - a.lead
seen = set(); caught = set()
for k, (t0, t1) in enumerate(runs):
    m = (v >= t0 - 0.02) & (v <= t1 + 0.02)
    if m.any(): seen.add(k)
    if (val[m] > 0.5).any(): caught.add(k)
print(f'{a.control}: {len(runs)} blinks in the clip, {len(seen)} with a solved frame in them, {len(caught)} caught over 0.5')
