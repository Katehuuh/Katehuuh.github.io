"""Marks of a label sheet -> labels.json. The marks file: lines "<row>: 4+ 5? 9+" (+ tongue out, ? unsure: left out); everything else on the sheet is "not out".
python -I mark.py <keys.json> <sheet number> <per sheet> <cols> <marks.txt>"""
import sys as _s, pathlib as _p; _s.path.insert(0, str(_p.Path(__file__).resolve().parent)); from paths import *
import sys, json, re; from pathlib import Path
W = WORK; K = json.load(open(sys.argv[1])); K = [k['key'] if isinstance(k, dict) else k for k in K]; n, per, cols = map(int, sys.argv[2:5]); f = W / 'pool' / 'labels.json'; L = json.load(open(f)) if f.exists() else {}
part = K[n * per:(n + 1) * per]; m = {}
for l in open(sys.argv[5]):
    if ':' not in l: continue
    r, t = l.split(':')
    for c, q in re.findall(r'(\d+)([+?])', t): assert int(c) < cols; m[int(r) * cols + int(c)] = 1 if q == '+' else -1
assert max(m) < len(part); 
for j, k in enumerate(part): L[k] = m.get(j, 0)
json.dump(L, open(f, 'w')); v = list(L.values()); print('sheet', len(part), 'marks', len(m), '| all: out', v.count(1), 'not', v.count(0), 'unsure', v.count(-1))
