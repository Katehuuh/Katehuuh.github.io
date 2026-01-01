import sys as _s, pathlib as _p; _s.path.insert(0, str(_p.Path(__file__).resolve().parent)); from paths import *
import sys; sys.path.insert(0, str(HERE))
import clipeval as ce, numpy as np, c8lib
def load(f): d = np.load(ce.W / f, allow_pickle=True); return {k: d[k] for k in d.files}
def best(Z, name, maxf=2.0):
    """thresholds on a grid; the largest hard tongue share with the hard false share and the others' share under the limits"""
    B = None
    for on in 1 / (1 + np.exp(-np.arange(-6, 5, 0.25))):
        R = ce.rule(Z, on, on * 0.55); S = {g: ce.summ(R, lambda c, g=g: ce.group(c) == g) for g in ('hard', 'beard', 'other')}
        if S['hard'][2] <= maxf and S['other'][2] <= 0.8 and (B is None or S['hard'][1] > B[1]['hard'][1]): B = (on, S)
    if B: print(f'{name:28} on {B[0]:.3f} | ' + ' | '.join(f'{g} {s[1]:.1f}% of {s[0][1]} / {s[2]:.2f}% of {s[0][3]}' for g, s in B[1].items()))
    else: print(name, 'none')
    return B
if __name__ == '__main__':
    for f in sys.argv[1:]:
        Z = load(f); Z = {k: v for k, v in Z.items() if k in ce.LAB}
        if len(Z) < 10: print(f, list(Z)[:5], len(Z)); continue
        for m in (1.0, 2.0, 4.0): best(Z, f.split('/')[-1][:20] + f' <= {m}%', m)
