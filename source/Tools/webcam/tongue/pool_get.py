"""Downloads the pool's images (Open Images on S3, anonymous https), resumable. python -I pool_get.py"""
import sys as _s, pathlib as _p; _s.path.insert(0, str(_p.Path(__file__).resolve().parent)); from paths import *
import json, time, urllib.request, sys
from pathlib import Path
from concurrent.futures import ThreadPoolExecutor, as_completed
W = WORK; D = W / 'pool' / 'img'
L = json.load(open(W / 'pool' / 'list.json'))
def get(i, split):
    f = D / i[:2] / f'{i}.jpg'
    if f.exists(): return 0
    for k in range(3):
        try:
            b = urllib.request.urlopen(f'https://open-images-dataset.s3.amazonaws.com/{split}/{i}.jpg', timeout=30).read()
            f.parent.mkdir(parents=True, exist_ok=True); t = f.with_suffix('.tmp'); t.write_bytes(b); t.replace(f); return len(b)
        except Exception as e:
            if '404' in str(e) or '403' in str(e): return -1
            time.sleep(1 + k)
    return -1
t0 = time.time(); n = b = bad = 0
with ThreadPoolExecutor(32) as ex:
    fs = [ex.submit(get, i, v[0]) for i, v in L.items()]
    for f in as_completed(fs):
        r = f.result(); n += 1
        if r < 0: bad += 1
        else: b += r
        if n % 2000 == 0: print(f'{n} of {len(L)}, {b >> 20} MB, missing {bad}, {time.time() - t0:.0f} s', flush=True)
print(f'done {n}, {b >> 20} MB, missing {bad}, {time.time() - t0:.0f} s', flush=True)
