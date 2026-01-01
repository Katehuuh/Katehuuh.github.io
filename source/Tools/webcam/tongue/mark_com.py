"""Labels of the Commons test faces, by eye, before any new network saw them. + out, ? left out (doubt, statue, second copy of a photo), the rest not out; b = beard or moustache."""
import sys as _s, pathlib as _p; _s.path.insert(0, str(_p.Path(__file__).resolve().parent)); from paths import *
import json, re; W = str(WORK); from collections import Counter
M = '''0: 0+ 1+ 2+ 3+ 4? 6? 8? 9+ 10? 11? 12?
1: 0+ 1? 2? 3+ 4+ 5? 6? 8+b 9+ 10+b 11? 12+
2: 0+ 1+ 2? 3+ 4? 5? 6? 7+ 9+ 10+b 11b
3: 0? 1+b 2+ 4? 5+ 6? 7+ 8? 9+ 11+ 12+b
4: 1+b 2+ 3? 5+ 6+ 7+ 8+ 10+ 11? 12?
5: 0+b 1+ 2+ 4+ 5? 6? 9? 10+ 11+ 12+b
6: 0b 1? 2+b 3+ 4+ 5? 6? 7+b 9+ 10+ 11+ 12+b
7: 0b 1+b 2? 3+ 4+ 5+b 6+ 7? 8? 10+ 11+ 12?
8: 0+ 1+ 3? 5? 6+b 7+ 8? 9+ 10+ 11+b
9: 0+ 1+ 2+ 3? 4+ 5? 6+ 7+ 8b 9+ 10? 11+
10: 0b 1+b 3? 4+ 5+ 7+ 8+b 9b 10? 12+b'''
Y = {i: 0 for i in range(143)}; B = []
for l in M.splitlines():
    r, t = l.split(':')
    for c, s, b in re.findall(r'(\d+)([+?]?)(b?)', t):
        i = int(r) * 13 + int(c); Y[i] = {'+': 1, '?': -1, '': 0}[s]
        if b: B.append(i)
json.dump(dict(y=[Y[i] for i in range(143)], beard=B), open(W + '/lab/com_labels.json', 'w')); print(Counter(Y.values()), 'bearded out', sum(Y[i] == 1 for i in B), 'bearded not', sum(Y[i] == 0 for i in B))
