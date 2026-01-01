"""The pool's image list from the kept Open Images labels: tongue candidates (all), hard other mouths, beards, close faces.
python -I pool_list.py -> W/pool/list.json {id: [split, tag]}"""
import sys as _s, pathlib as _p; _s.path.insert(0, str(_p.Path(__file__).resolve().parent)); from paths import *
import csv, json, re, random
from pathlib import Path
from collections import defaultdict, Counter
W = WORK; O = W / 'oi'
NAME = dict((r[0], r[1]) for r in csv.reader(open(O / 'oidv7-class-descriptions.csv', encoding='utf-8')) if len(r) > 1)
yes, no = defaultdict(set), defaultdict(set)
sp = {}
for split in ('validation', 'test', 'train'):
    for r in csv.reader(open(O / f'labels_{split}.csv', encoding='utf-8')):
        if len(r) < 4 or r[0] == 'ImageID': continue
        (yes if float(r[3]) > 0.5 else no)[NAME.get(r[2], r[2])].add(r[0]); sp[r[0]] = split
mach = defaultdict(list)
for r in csv.reader(open(O / 'machine_train.csv', encoding='utf-8')):
    if len(r) < 4 or r[0] == 'ImageID': continue
    mach[NAME.get(r[2], r[2])].append((float(r[3]), r[0]))
print('human yes', {k: len(v) for k, v in sorted(yes.items(), key=lambda t: -len(t[1]))})
rnd = random.Random(8); L = {}
def add(ids, tag):
    n = 0
    for i in ids:
        if i not in L: L[i] = [sp.get(i, 'train') if tag != 'x' else 'train', tag]; n += 1
    print(f'{tag:14} +{n}')
add(sorted(yes['Tongue']), 'tongue_yes'); add(sorted(no['Tongue']), 'tongue_no'); add([i for s, i in sorted(mach['Tongue'], reverse=True)], 'tongue_mach')
animal = yes['Dog'] | yes['Cat'] | yes['Snout'] | {i for s, i in mach['Dog'] + mach['Cat'] + mach['Snout'] if s >= 0.6}
print('animals', len(animal))
def pick(cls, n, tag):
    h = sorted(yes[cls] - animal); rnd.shuffle(h)
    m = [i for s, i in sorted(mach[cls], reverse=True) if i not in animal and i not in no[cls]]
    m = m[:max(n * 2, 1)]; rnd.shuffle(m)
    add((h[:n // 2] + m)[:n], tag)
for c, n in (('Yawn', 600), ('Kiss', 900), ('Shout', 500), ('Smoking', 1200), ('Cigarette', 600), ('Lollipop', 300), ('Toothbrush', 300), ('Ice cream cone', 600), ('Chewing gum', 100), ('Bubble gum', 100),
             ('Whistle', 200), ('Straw', 300), ('Drinking', 1800), ('Eating', 3000), ('Singing', 3000), ('Laugh', 3500), ('Tooth', 5000), ('Lipstick', 1400), ('Dentist', 200), ('Beard', 7000), ('Moustache', 4000), ('Selfie', 5000), ('Lip', 6000), ('Human mouth', 5000)):
    pick(c, n, c.lower().replace(' ', '_'))
(W / 'pool').mkdir(exist_ok=True)
json.dump(L, open(W / 'pool' / 'list.json', 'w'))
print('images', len(L), Counter(v[0] for v in L.values()))
