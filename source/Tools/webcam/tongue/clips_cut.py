"""The labelled clips' mouths cut again with the training's geometry (geom.py), from cycle 6's landmarks. MEASURING ONLY, never training.
python -I clips_cut.py <jobs.json> -> W/clips/<clip>.npz"""
import sys as _s, pathlib as _p; _s.path.insert(0, str(_p.Path(__file__).resolve().parent)); from paths import *
import sys, json, time
from pathlib import Path
import numpy as np, cv2
sys.path.insert(0, str(Path(__file__).parent)); sys.path.insert(0, str(WEBCAM))
from geom import *
from mouth_data import frames
cv2.setNumThreads(1)
W = WORK; (W / 'clips').mkdir(exist_ok=True)
KEEP = np.r_[835:954, 980:1230]; t0 = time.time()
for name, npz, video, scale in json.load(open(sys.argv[1])):
    out = W / 'clips' / f'{name}.npz'
    if out.exists(): continue
    wait_ram(); L = np.load(npz)['lm']; C = np.zeros((len(L), STORE, STORE, 3), np.uint8); ok = np.zeros(len(L), bool); U = np.zeros(len(L), np.float32); sw = np.zeros(len(L), bool)
    for i, img in enumerate(frames(video, 0, 15, scale)):
        if i >= len(L): break
        if np.isnan(L[i][0, 0]): continue
        U[i] = unit(L[i]); C[i] = cut(img, L[i], WIDE * U[i], STORE); ok[i] = True; sw[i] = L[i][EB][0] < L[i][EA][0]
    np.savez(out, crop=C, lm=L[:, KEEP].astype(np.float32), ok=ok, U=U)
    print(name, len(L), 'frames', int(ok.sum()), 'ok; eyes against x order in', int(sw.sum()), f'{time.time() - t0:.0f} s', flush=True)
print('done', flush=True)
