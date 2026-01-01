"""The tongue check's numbers in a run's trace (WEBCAM F lines: tg = [rel, raw, value, dark]; rel and dark change on the head network's frames).
  python -I Tools/webcam/tg_stats.py <console.log> [<console.log> ...]   per run: frames, rel quantiles, the tongue control's share over 0.3, its longest run"""
import json, sys
import numpy as np
for path in sys.argv[1:]:
    rel, val, eye = [], [], []
    for line in open(path, encoding='utf-8', errors='replace'):
        at = line.find('WEBCAM F {')
        if at < 0: continue
        f = json.loads(line[at + 9:])
        if f.get('calib'): continue
        val.append(f['tg'][2]); eye.append(f.get('eye', 0))
        rel.append(f['tg'][0])
    rel, val = np.array(rel), np.array(val)
    on = val > 0.3; run = best = 0
    for o in on: run = run + 1 if o else 0; best = max(best, run)
    q = np.percentile(rel, [50, 90, 99, 100]).round(2) if len(rel) else []
    print(f"{path.split(chr(92))[-2]:14s} frames {len(val):5d} eye px {np.median(eye):6.1f}  rel p50/p90/p99/max {q}  tongue>0.3 {100 * on.mean():5.1f} %  longest {best} frames")

