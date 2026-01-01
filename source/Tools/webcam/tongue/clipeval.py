"""The labelled clips as a measuring set (people in no training here): scores a network on them and prints the tongue and the false frames per clip and per person."""
import sys as _s, pathlib as _p; _s.path.insert(0, str(_p.Path(__file__).resolve().parent)); from paths import *
import sys, json; from pathlib import Path; sys.path.insert(0, str(Path(__file__).parent))
from tlib import *
import c8lib
C6 = CLIP_LABELS; LAB = {}
for f in ('labels_pexels', 'labels_pexels2', 'labels_pexels3', 'labels_holdout', 'labels_clips'):
    for k, v in json.load(open(C6 / f'{f}.json')).items():
        if not k.startswith('_'): LAB[k] = v
LAB.update(c8lib.new_labels()); OLDLAB = dict(LAB)
if not os.environ.get('OLDLAB'): import relabel; relabel.apply(LAB)
def group(c): return 'hard' if c in c8lib.HARD else 'beard' if c8lib.PERSON.get(c, c) in c8lib.BEARDS or c in c8lib.BEARDS else 'other'
CLIPS = CACHE / 'clips' if (CACHE / 'clips').exists() else W / 'clips'
def clip_list(): return [p.stem for p in shards(CLIPS) if p.stem in LAB]
@torch.no_grad()
def score_clips(net, fn=None, side=SIDE, size=SIZE):
    """-> {clip: logits (nan without a face)}"""
    out = {}
    for c in clip_list():
        d = np.load(CLIPS / f'{c}.npz'); X = torch.from_numpy(d['crop']); z = []
        for k in range(0, len(X), 256):
            v = view(X[k:k + 256].cuda(), side, size); v = torch.round(v * 255) / 255
            if fn: v = fn(v)
            with torch.autocast('cuda', torch.bfloat16): z.append(net(v).float().cpu())
        z = torch.cat(z).numpy(); z[~d['ok']] = np.nan; out[c] = z
    return out
def rule(Z, on, off, ema=0.5, hold=2):
    R = {}
    for c, z in Z.items():
        p = 1 / (1 + np.exp(-np.where(np.isnan(z), -20, z))); y, _ = c8lib.y_of(LAB[c], len(p)); s = c8lib.temporal(p, on, off, ema, hold)
        R[c] = (int(s[y == 1].sum()), int((y == 1).sum()), int(s[y == 0].sum()), int((y == 0).sum()))
    return R
def summ(R, sel):
    a = np.array([v for c, v in R.items() if sel(c)]).reshape(-1, 4).sum(0); return a, 100 * a[0] / max(1, a[1]), 100 * a[2] / max(1, a[3])
def report(Z, on=0.41, off=0.21, full=False):
    R = rule(Z, on, off); L = []
    for n, sel in (('hard', lambda c: group(c) == 'hard'), ('beards', lambda c: group(c) == 'beard'), ('other people', lambda c: group(c) == 'other'), ('all', lambda c: True)):
        a, t, f = summ(R, sel); L.append(f'{n}: tongue {t:.1f}% of {a[1]}, false {f:.2f}% of {a[3]}')
    per = {}
    for c, v in R.items(): per.setdefault(c8lib.PERSON.get(c, c), []).append(v)
    pm = [100 * np.sum([x[0] for x in v]) / np.sum([x[1] for x in v]) for v in per.values() if np.sum([x[1] for x in v]) > 0]
    print(f'on {on} off {off} | ' + ' | '.join(L) + f' | people alike {np.mean(pm):.1f}% of {len(pm)}', flush=True)
    if full:
        for p, v in sorted(per.items(), key=lambda t: t[0]):
            a = np.sum(v, 0)
            if a[1] or a[2]: print(f'   {p:22} tongue {a[0]:4} of {a[1]:4}   false {a[2]:4} of {a[3]:5}')
    return R
