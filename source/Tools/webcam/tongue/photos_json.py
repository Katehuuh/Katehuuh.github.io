"""The labels by eye, by photo -> Tools/webcam/tongue_photos.json (photo id, the lips' middle in its pixels, 1 out / 0 not / -1 unsure; the split by photographer). Light."""
import sys as _s, pathlib as _p; _s.path.insert(0, str(_p.Path(__file__).resolve().parent)); from paths import *
import json; from pathlib import Path; import numpy as np, sys; W = WORK; sys.path.insert(0, str(W / 'scripts')); from split import split_of
L = json.load(open(W / 'pool' / 'labels.json')); O = {}; n = {}
for p in sorted((W / 'pool' / 'faces').glob('*.npz')):
    if not p.stem.isdigit(): continue
    K = {int(k.split(':')[1]): v for k, v in L.items() if k.startswith(p.stem + ':')}
    if not K: continue
    d = np.load(p); ids, lm = d['id'], d['lm']
    for i, v in sorted(K.items()): a = str(ids[i]); c = lm[i, 3:59].mean(0); O.setdefault(a, [split_of(a)]).append([int(round(float(c[0]))), int(round(float(c[1]))), v]); k = (split_of(a), v); n[k] = n.get(k, 0) + 1
t = '{\n "_doc": "Open Images V7 photos (train part) labelled by eye for the webcam tongue network, cycle 8 (Docs/CYCLE8_TONGUE.md): photo id: [split by photographer, [the lips middle x, y in the 1024-pixel photo, 1 tongue out / 0 not / -1 unsure], ...]. Photos CC BY 2.0, their authors in Open Images own image lists.",\n' + ',\n'.join(f' "{a}": {json.dumps(v, separators=(",", ":"))}' for a, v in sorted(O.items())) + '\n}\n'
Path(sys.argv[1]).write_text(t, encoding='utf-8', newline='\n'); json.loads(t); print(len(O), 'photos', len(t), 'bytes', sorted(n.items()))
