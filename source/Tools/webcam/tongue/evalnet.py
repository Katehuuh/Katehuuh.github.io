"""GPU job: one network or a mean of several on the measuring clips (clean, dim, lamp, washed out, 32 pixels; heads turned far apart) and on the validation photos.
python -I evalnet.py <name[+name...]> [on off] [--pert] [--soft <out npz>] [--full]        --soft: also the mean logit of every pool face that is not a test person's, for the students
The rule's threshold is searched on the clips when none is given (a development number, said so)."""
import sys as _s, pathlib as _p; _s.path.insert(0, str(_p.Path(__file__).resolve().parent)); from paths import *
import sys, time; from pathlib import Path; sys.path.insert(0, str(Path(__file__).parent)); T0 = time.time()
from tlib import *; import clipeval as ce, c8lib; from split import split_of
A = [a for a in sys.argv[1:] if not a.startswith('--')]; names = A[0].split('+'); fixed = tuple(map(float, A[1:3])) if len(A) >= 3 else None; soft = sys.argv[sys.argv.index('--soft') + 1] if '--soft' in sys.argv else None
if soft and soft in A: A.remove(soft); fixed = tuple(map(float, A[1:3])) if len(A) >= 3 else None
def load(n):
    d = torch.load(W / 'nets' / f'{n}.pt'); m = Net(d['kind']); m.load_state_dict({k: v.float() if v.dtype.is_floating_point else v for k, v in d['net'].items()}); return m.cuda().eval()
class Mean(nn.Module):
    def __init__(self, L): super().__init__(); self.L = nn.ModuleList(L)
    def forward(self, x): return torch.stack([m(x).float() for m in self.L]).mean(0)
net = Mean([load(n) for n in names]).eval(); g = torch.Generator(device='cuda').manual_seed(1)
PERT = {'clean': None, 'dim (x 0.4, noise)': lambda x: (x * 0.4 + torch.randn(x.shape, generator=g, device='cuda') * 0.02).clamp(0, 1), 'warm lamp': lambda x: (x * torch.tensor([1.15, 1.0, 0.7], device='cuda').view(1, 3, 1, 1)).clamp(0, 1),
        'cool light': lambda x: (x * torch.tensor([0.8, 1.0, 1.15], device='cuda').view(1, 3, 1, 1)).clamp(0, 1), 'washed out (x 1.6)': lambda x: (x * 1.6).clamp(0, 1), '32 pixels': lambda x: F.interpolate(F.interpolate(x, size=(32, 32), mode='area'), size=x.shape[2:], mode='bilinear', align_corners=False)}
Z = ce.score_clips(net); np.savez(W / 'nets' / f'{A[0]}_clips.npz', **Z)
G = [('hard', lambda c: ce.group(c) == 'hard'), ('beards', lambda c: ce.group(c) == 'beard'), ('others', lambda c: ce.group(c) == 'other')]
def line(Z, on, off): R = ce.rule(Z, on, off); return ' | '.join(f'{n} {s[1]:.1f}% / {s[2]:.2f}%' for n, s in ((n, ce.summ(R, q)) for n, q in G)), R
print(f'== {A[0]}: tongue frames shown / other frames shown', flush=True)
for on in (0.2, 0.3, 0.4, 0.5, 0.6, 0.7, 0.8): print(f'on {on} off {on * 0.55:.2f}: ' + line(Z, on, on * 0.55)[0], flush=True)
on, off = fixed or (0.5, 0.275); L, R = line(Z, on, off); print(f'chosen on {on} off {off}'); per = {}
for c, v in R.items(): per.setdefault(c8lib.PERSON.get(c, c), []).append((c, v))
for p, v in sorted(per.items()):
    a = np.sum([x[1] for x in v], 0)
    if ('--full' in sys.argv and (a[1] or a[2])) or (a[1] and a[0] < 0.85 * a[1]) or a[2] > 3: print(f'   {p:14} tongue {a[0]:4} of {a[1]:4}  false {a[2]:3} of {a[3]:5}' + ('   ' + '  '.join(f'{c}: {x[0]}/{x[1]} f{x[2]}' for c, x in v) if len(v) > 1 else ''), flush=True)
# heads turned far: the eyes' distance below 0.7 of 1.35 x eyes to mouth
T = [0, 0, 0, 0]
for c, z in Z.items():
    lm = np.load(ce.CLIPS / f'{c}.npz')['lm']; a, b, l = lm[:, 59], lm[:, 89], lm[:, 3:59].mean(1); t = np.hypot(*(a - b).T) < 0.7 * 1.35 * np.hypot(*((a + b) / 2 - l).T); p = 1 / (1 + np.exp(-np.where(np.isnan(z), -20, z))); s = c8lib.temporal(p, on, off) > 0; y, _ = c8lib.y_of(ce.LAB[c], len(p))
    T[0] += int((s & t & (y == 1)).sum()); T[1] += int((t & (y == 1)).sum()); T[2] += int((s & t & (y == 0)).sum()); T[3] += int((t & (y == 0)).sum())
print(f'heads turned far: tongue {T[0]} of {T[1]}, false {T[2]} of {T[3]}', flush=True)
if '--pert' in sys.argv:
    for n, f in PERT.items(): print(f'{n:20}', line(ce.score_clips(net, f), on, off)[0], flush=True)
# photos: the validation people by tag, one picture, p > on
TAG = json.load(open(W / 'pool' / 'list.json')); LB = json.load(open(W / 'pool' / 'labels.json')); K, S, ID = [], [], []
mt = np.load(CACHE / 'meta.npz'); ids, keys = mt['id'].tolist(), mt['key']; fm = np.memmap(CACHE / 'pool.u8', np.uint8, 'r', shape=(len(ids), STORE, STORE, 3)); m = np.where([(soft is not None and split_of(i) != 'test') or split_of(i) == 'val' for i in ids])[0]; K = keys[m].tolist(); ID = [ids[i] for i in m]
with torch.no_grad(), torch.autocast('cuda', torch.bfloat16):
    for k in range(0, len(m), 256): v = view(torch.from_numpy(fm[m[k:k + 256]]).cuda()); S.append(((net(v) + net(v.flip(3))) / 2).float().cpu().numpy())
S = np.concatenate(S); P = 1 / (1 + np.exp(-S)); Y = np.array([LB.get(k, -2) for k in K]); val = np.array([split_of(i) == 'val' for i in ID]); tg = np.array([TAG.get(i, ['', 'gen'])[1] for i in ID]); n1 = val & (Y == 1); n0 = val & (Y == 0)
print(f'validation photos: out {int((P[n1] > on).sum())} of {n1.sum()}, labelled not {int((P[n0] > on).sum())} of {n0.sum()}, nobody labelled {int((P[val & (Y == -2)] > on).sum())} of {(val & (Y == -2)).sum()}')
print('   by tag, not labelled out: ' + ', '.join(f'{t} {int((P[m] > on).sum())}/{m.sum()}' for t in ('beard', 'box_beard', 'moustache', 'eating', 'drinking', 'selfie', 'lipstick', 'smoking', 'laugh') for m in [val & (tg == t) & (Y < 1) & (Y != -1)]))
if soft: np.savez(soft, key=np.array(K), p=P, z=S)
print(f'done {time.time() - T0:.0f} s', flush=True)
