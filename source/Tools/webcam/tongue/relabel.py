"""Corrections of the measuring clips' labels, by eye. Rule: the tongue lies on or over the lower lip or passes the lips' line = out."""
import sys as _s, pathlib as _p; _s.path.insert(0, str(_p.Path(__file__).resolve().parent)); from paths import *
FIX = {'8628072': {'out': [(26, 36), (61, 83), (87, 101)], 'unsure': [(24, 25), (37, 60), (84, 86), (102, 104)]},   # laughing with the tongue over the lower teeth and lip; a hand passes in 37-60
       '6968777': {'out': [(58, 59), (259, 260)], 'unsure': [(56, 57)]},
       '4586446': {'out': [], 'unsure': [(0, 1), (77, 77), (140, 141)]}}                                                 # frames on the way: the mouth nearly closed
def apply(LAB):
    for c, f in FIX.items():
        if c not in LAB: continue
        l = LAB[c] = dict(LAB[c]); t = []
        for a in l['tongue']:                       # cut the unsure frames out of the tongue runs
            runs = [(int(a[0]), int(a[1]))]
            for u0, u1 in f['unsure']: runs = [r for x, y in runs for r in ((x, min(y, u0 - 1)), (max(x, u1 + 1), y)) if r[0] <= r[1]]
            t += [[x, y, *a[2:3]] for x, y in dict.fromkeys(runs)]
        l['tongue'] = t + [[a, b, 'c'] for a, b in f['out']]; l['ignore'] = [i for i in l['ignore']] + [[a, b] for a, b in f['unsure']]
    return LAB
