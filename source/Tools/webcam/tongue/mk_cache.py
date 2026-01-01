import sys as _s, pathlib as _p; _s.path.insert(0, str(_p.Path(__file__).resolve().parent)); from paths import *
import sys, json; from pathlib import Path; import numpy as np
W = WORK; C = Path(mwh_path('MWH_TONGUE_CACHE', True) or WORK / 'cache'); C.mkdir(exist_ok=True); S = sorted(p for p in (W / 'pool' / 'faces').glob('*.npz') if p.stem.isdigit()); ID, KEY, U, MW = [], [], [], []
with open(C / 'pool.u8', 'wb') as f:
    for p in S:
        d = np.load(p); k = len(d['id'])
        if not k: continue
        f.write(d['crop'].tobytes()); lm = d['lm']; ID += d['id'].tolist(); KEY += [f'{p.stem}:{i}' for i in range(k)]; U.append(d['U']); MW.append(np.hypot(*(lm[:, 3] - lm[:, 31]).T) / d['U'])
np.savez(C / 'meta.npz', id=np.array(ID), key=np.array(KEY), U=np.concatenate(U), mw=np.concatenate(MW)); json.dump(dict(parts=[p.stem for p in S]), open(C / 'pool.json', 'w')); print(len(ID), 'faces')
