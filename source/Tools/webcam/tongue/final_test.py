"""THE UNTOUCHED TEST, to be run ONCE, when the network and its thresholds are chosen: photos of people in no training and in no choice of ours.
Open Images test people (split.py: 15 % of the photographers) and the Commons photos (labelled by eye before any new network saw them). One picture, p > on.
GPU, under the lock: python -I final_test.py <net>=<on> [<net>=<on> ...]     the shipped network of cycle 7 (its own crop, on 0.41) is scored beside them. Writes final_test.npz and the list of the unlabelled faces a network calls out, to be looked at."""
import sys as _s, pathlib as _p; _s.path.insert(0, str(_p.Path(__file__).resolve().parent)); from paths import *
import sys, time; from pathlib import Path; sys.path.insert(0, str(Path(__file__).parent)); from tlib import *; from split import split_of, M; from transformers import CLIPModel
assert any('=' in a for a in sys.argv[1:]), 'name the networks and their thresholds'
assert not (W / 'final_test.npz').exists() or '--again' in sys.argv, 'the untouched test was scored already'
LB = json.load(open(W / 'pool' / 'labels.json')); CJ = json.load(open(W / 'lab' / 'com_labels.json')); CL = {f'c:{i}': v for i, v in enumerate(CJ['y'])}; CB = {f'c:{i}' for i in CJ['beard']}; TAG = json.load(open(W / 'pool' / 'list.json')); X, K, ID, Y, MW = [], [], [], [], []
def add(p, part, lab, keep):
    d = np.load(p); lm = d['lm']; mw = np.hypot(*(lm[:, 3] - lm[:, 31]).T) / d['U']
    for i, a in enumerate(d['id'].tolist()):
        if keep(a): X.append(d['crop'][i]); K.append(f'{part}:{i}'); ID.append(a); Y.append(lab.get(f'{part}:{i}', -2)); MW.append(mw[i])
mt = np.load(CACHE / 'meta.npz'); al, ky = mt['id'].tolist(), mt['key'].tolist(); fm = np.memmap(CACHE / 'pool.u8', np.uint8, 'r', shape=(len(al), STORE, STORE, 3)); I = [i for i, a in enumerate(al) if split_of(a) == 'test']
K += [ky[i] for i in I]; ID += [al[i] for i in I]; Y += [LB.get(ky[i], -2) for i in I]; MW += mt['mw'][I].tolist(); n_oi = len(I); add(W / 'commons' / 'faces' / 'c.npz', 'c', CL, lambda a: True)
XC = np.array(X, np.uint8); X = torch.empty((n_oi + len(XC), STORE, STORE, 3), dtype=torch.uint8)
for k in range(0, n_oi, 256): X[k:min(n_oi, k + 256)] = torch.from_numpy(fm[I[k:k + 256]])
X[n_oi:] = torch.from_numpy(XC); print('Open Images test faces', n_oi, 'Commons', len(XC), flush=True)
Y = np.array(Y); MW = np.array(MW); who = np.array([M[a][1] if a in M else a for a in ID]); oi = np.arange(len(X)) < n_oi; tag = np.array([TAG.get(a, ['', 'commons'])[1] for a in ID]); S = {}
def run(f, bs=256): return torch.cat([f(k, X[k:k + bs].cuda()) for k in range(0, len(X), bs)]).float().cpu().numpy()
with torch.no_grad(), torch.autocast('cuda', torch.bfloat16):
    for a in sys.argv[1:]:
        if '=' not in a: continue
        n, on = a.split('='); d = torch.load(W / 'nets' / f'{n}.pt'); net = Net(d['kind']); net.load_state_dict({k: v.float() if v.dtype.is_floating_point else v for k, v in d['net'].items()}); net.cuda().eval(); S[n] = (run(lambda k, x: net(torch.round(view(x) * 255) / 255)), float(on)); del net
    m = CLIPModel.from_pretrained('openai/clip-vit-base-patch16', cache_dir=HF7 + r'\hub').eval().cuda(); h = np.load(C7 / 'head.npz'); w, b = torch.tensor(h['w']).cuda().float(), float(h['b']); side = torch.tensor(np.clip(2.2 * MW, 0.3, 1.8), dtype=torch.float32).cuda()
    def old(k, x): e = m.get_image_features(pixel_values=(view(x, side[k:k + len(x)]) - MEAN.cuda()) / STD.cuda()); e = e if torch.is_tensor(e) else e.pooler_output; return F.normalize(e.float(), dim=-1) @ w + b
    S['cycle 7'] = (run(old), 0.41)
np.savez(W / 'final_test.npz', key=K, id=ID, y=Y, who=who, oi=oi, tag=tag, **{f'z {n}': z for n, (z, _) in S.items()}, on=json.dumps({n: o for n, (_, o) in S.items()})); seen = set()
for n, (z, on) in S.items():
    p = 1 / (1 + np.exp(-z)); s = p > on; print(f'== {n} (on {on})')
    for g, q in (('Open Images', oi), ('Commons', ~oi)):
        t, o, u = q & (Y == 1), q & (Y == 0), q & (Y == -2); print(f'  {g}: out {int(s[t].sum())} of {t.sum()} photos ({len(set(who[t]))} photographers), labelled not {int(s[o].sum())} of {o.sum()}, nobody labelled {int(s[u].sum())} of {u.sum()}')
    bm = np.array([k in CB for k in K]); print(f'  Commons, beard or moustache: out {int(s[bm & (Y == 1)].sum())} of {(bm & (Y == 1)).sum()}, not {int(s[bm & (Y == 0)].sum())} of {(bm & (Y == 0)).sum()}')
    print('  by tag, not labelled out: ' + ', '.join(f'{t} {int(s[m].sum())}/{m.sum()}' for t in ('beard', 'box_beard', 'moustache', 'eating', 'drinking', 'selfie', 'lipstick', 'smoking', 'laugh') for m in [oi & (tag == t) & ((Y == -2) | (Y == 0))])); seen |= {K[i] for i in np.where(s & (Y == -2))[0]}
json.dump(sorted(seen), open(W / 'lab' / 'final_seen.json', 'w')); print('unlabelled faces that a network calls out, to look at:', len(seen))
