"""Owner, licence and rotation of the pool's images from Open Images' image list (streamed). python -I pool_meta.py -> pool/meta.json"""
import sys as _s, pathlib as _p; _s.path.insert(0, str(_p.Path(__file__).resolve().parent)); from paths import *
import json, csv, io, urllib.request, time
from pathlib import Path
W = WORK
L = json.load(open(W / 'pool' / 'list.json')); M = {}; t0 = time.time()
from collections import Counter
for u in ('https://storage.googleapis.com/openimages/2018_04/validation/validation-images-with-rotation.csv', 'https://storage.googleapis.com/openimages/2018_04/test/test-images-with-rotation.csv',
          'https://storage.googleapis.com/openimages/v6/oidv6-train-images-with-labels-with-rotation.csv'):
    r = csv.DictReader(io.TextIOWrapper(urllib.request.urlopen(u, timeout=60), encoding='utf-8', newline=''))
    for d in r:
        if d['ImageID'] in L: M[d['ImageID']] = [d['License'], d['AuthorProfileURL'], d['Author'], d['Title'][:80], d.get('Rotation') or '', d['OriginalLandingURL'], d['OriginalURL'], d['Thumbnail300KURL']]
    print(u.rsplit('/', 1)[1], len(M), f'{time.time() - t0:.0f} s', flush=True)
json.dump(M, open(W / 'pool' / 'meta.json', 'w'))
print('done', len(M), 'of', len(L), 'licences', Counter(v[0] for v in M.values()), 'authors', len({v[1] for v in M.values()}))
