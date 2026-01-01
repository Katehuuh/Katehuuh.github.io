"""Streams Open Images V7's human-verified image-level labels and keeps the rows of the wanted classes (never stores the whole file).
  python -I oi_labels.py <out folder> [split ...]      -> <out>/labels_<split>.csv  (ImageID,Source,LabelName,Confidence)"""
import sys as _s, pathlib as _p; _s.path.insert(0, str(_p.Path(__file__).resolve().parent)); from paths import *
import sys, time, urllib.request
from pathlib import Path
WANT = {'/m/0fjkt': 'Tongue', '/m/015h_t': 'Beard', '/m/0ds5b': 'Facial hair', '/m/0bby24z': 'Moustache', '/m/0283dt1': 'Human mouth', '/m/06pj2k': 'Lip',
        '/m/019nj4': 'Smile', '/m/01j3sz': 'Laugh', '/m/01j423': 'Yawn', '/m/0db6d': 'Kiss', '/m/01f5gx': 'Eating', '/m/02xcpb': 'Lollipop', '/m/012xff': 'Toothbrush',
        '/m/03qc9zr': 'Shout', '/m/015lz1': 'Singing', '/m/06c7f7': 'Lipstick', '/m/01qcsb': 'Chewing gum', '/m/01gfm_': 'Bubble gum', '/m/0hjbz': 'Drinking',
        '/m/0l156k': 'Whistle', '/m/0sgh53y': 'Selfie', '/m/01k74n': 'Facial expression', '/m/0cnxs6x': 'Tooth', '/m/0dzct': 'Human face', '/m/0bt9lr': 'Dog',
        '/m/01yrx': 'Cat', '/m/05mqq3': 'Snout', '/m/0jnvp': 'Baby', '/m/01bgsw': 'Toddler', '/m/0ytgt': 'Child', '/m/04yx4': 'Man', '/m/03bt1vf': 'Woman',
        '/m/02vxs3q': 'Smoking', '/m/0cxn2': 'Ice cream', '/m/027kl1': 'Ice cream cone', '/m/0hg7b': 'Microphone', '/m/01k9lj': 'Jaw', '/m/0f9swq': 'Chin'}
URL = {'train': 'https://storage.googleapis.com/openimages/v7/oidv7-train-annotations-human-imagelabels.csv',
       'validation': 'https://storage.googleapis.com/openimages/v7/oidv7-val-annotations-human-imagelabels.csv',
       'test': 'https://storage.googleapis.com/openimages/v7/oidv7-test-annotations-human-imagelabels.csv'}
out = Path(sys.argv[1]); out.mkdir(parents=True, exist_ok=True)
for split in sys.argv[2:] or ['validation', 'test', 'train']:
    dst = out / f'labels_{split}.csv'
    if dst.exists(): print(split, 'exists'); continue
    t0 = time.time(); n = k = 0; got = 0
    req = urllib.request.Request(URL[split], headers={'User-Agent': 'python-urllib'})
    with urllib.request.urlopen(req, timeout=120) as r, open(str(dst) + '.part', 'w', encoding='utf-8', newline='\n') as f:
        total = int(r.headers.get('Content-Length') or 0)
        for raw in r:
            got += len(raw); n += 1
            p = raw.split(b',')
            if len(p) >= 4 and p[2].decode() in WANT: f.write(raw.decode().rstrip('\r\n') + '\n'); k += 1
            if n % 5000000 == 0: print(f'{split}: {n / 1e6:.0f} M rows, kept {k}, {got / 1e6:.0f} of {total / 1e6:.0f} MB, {time.time() - t0:.0f} s', flush=True)
    (out / (dst.name + '.part')).rename(dst)
    print(f'{split}: done, {n} rows, kept {k}, {got / 1e6:.0f} MB, {time.time() - t0:.0f} s', flush=True)
