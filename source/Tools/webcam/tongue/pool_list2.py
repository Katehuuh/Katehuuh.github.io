"""Adds the images with a big mouth or beard box to the pool's list (after pool_get.py has ended). python -I pool_list2.py"""
import sys as _s, pathlib as _p; _s.path.insert(0, str(_p.Path(__file__).resolve().parent)); from paths import *
import json
from pathlib import Path
from collections import Counter
W = WORK; L = json.load(open(W / 'pool' / 'list.json'))
S = {}
for l in open(W / 'oi' / 'boxes_train.csv'):
    c = l.strip().split(','); w = float(c[3]) - float(c[2]); S.setdefault(c[1], {}).setdefault(c[0], 0); S[c[1]][c[0]] = max(S[c[1]][c[0]], w)
for k in ('beard', 'mouth'):
    n = 0
    for i, w in sorted(S.get(k, {}).items(), key=lambda t: -t[1]):
        if i not in L and n < 16000: L[i] = ['train', 'box_' + k]; n += 1
    print(k, 'images', len(S.get(k, {})), 'new', n)
json.dump(L, open(W / 'pool' / 'list.json', 'w')); print(len(L))
