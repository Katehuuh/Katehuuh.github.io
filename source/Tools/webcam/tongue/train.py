"""GPU job: train or distil a tongue network on Open Images people only. Resumable (--minutes a piece).
python -I train.py --net b16 --out <name> [--soft <npz>] [--epochs 12] [--lr 2e-5] [--minutes 8.5]"""
import sys as _s, pathlib as _p; _s.path.insert(0, str(_p.Path(__file__).resolve().parent)); from paths import *
import sys, time, argparse, hashlib; from pathlib import Path; sys.path.insert(0, str(Path(__file__).parent)); T0 = time.time()
from tlib import *
ap = argparse.ArgumentParser(); ap.add_argument('--net', default='b16'); ap.add_argument('--out', required=True); ap.add_argument('--soft', default=''); ap.add_argument('--steps', type=int, default=3000); ap.add_argument('--bs', type=int, default=128)
ap.add_argument('--lr', type=float, default=2e-5); ap.add_argument('--decay', type=float, default=0.8); ap.add_argument('--hlr', type=float, default=5e-4); ap.add_argument('--minutes', type=float, default=8.5); ap.add_argument('--pos', type=float, default=0.35); ap.add_argument('--hardneg', type=float, default=0.25); ap.add_argument('--seed', type=int, default=1); ap.add_argument('--final', action='store_true'); ap.add_argument('--size', type=int, default=SIZE); ap.add_argument('--init', default=''); ap.add_argument('--sus', default='r1_b16')
ap.add_argument('--real', type=float, default=0.0, help='the share of real photos among the tongues of a batch (0: as they are in the pool)'); ap.add_argument('--pool', action='store_true', help='also score every pool face that is not a test person''s (75 s)'); ap.add_argument('--teacher', default='', help='networks whose mean logit on the SAME changed picture is the target (labelled faces: 0.3 of their label)'); a = ap.parse_args(); torch.manual_seed(a.seed); np.random.seed(a.seed); torch.backends.cuda.matmul.allow_tf32 = True; O = W / 'nets'; O.mkdir(exist_ok=True)
from split import split_of
X, ID, KEY, U, MW = load_pool(); L = json.load(open(W / 'pool' / 'labels.json')); sp = np.array([split_of(i) for i in ID])
y = np.array([L.get(k, -2) for k in KEY]); print('faces', len(X), 'split', {s: int((sp == s).sum()) for s in ('train', 'val', 'test')}, 'labels', {int(v): int((y == v).sum()) for v in np.unique(y)}, f'{time.time() - T0:.0f} s', flush=True)
s7 = dict(zip(*(np.load(W / 'pool' / 'score7.npz')[k].tolist() for k in ('key', 'z')))); z7 = np.array([s7.get(k, 9.0) for k in KEY])
q = np.where(y >= 0, y, 0).astype(np.float32); use = (sp == 'train') if not a.final else np.isin(sp, ['train', 'val'])
if a.soft: d = np.load(a.soft); m = dict(zip(d['key'].tolist(), d['p'].tolist())); q = np.array([m.get(k, np.nan) for k in KEY], np.float32); q = np.where(y >= 0, 0.6 * q + 0.4 * np.clip(y, 0, 1), q).astype(np.float32); use &= ~np.isnan(q); q = np.nan_to_num(q)
elif not a.teacher:
    zr = np.full(len(KEY), -9.0)
    for f in a.sus.split(','):
        if f and (O / f'{f}_pool.npz').exists(): d = np.load(O / f'{f}_pool.npz'); m = dict(zip(d['key'].tolist(), d['z'].tolist())); zr = np.maximum(zr, [m.get(k, -9.0) for k in KEY])
    use &= (y >= 0) | ((y == -2) & (z7 < -1.0) & (zr < -1.5))
hard = json.load(open(W / 'pool' / 'list.json')); tag = np.array([hard.get(i, ['', 'gen'])[1] for i in ID]); gen = tag == 'gen'; ish = np.isin(tag, ['tongue_yes', 'tongue_no', 'tongue_mach', 'yawn', 'kiss', 'lollipop', 'shout', 'toothbrush', 'ice_cream_cone', 'smoking', 'chewing_gum', 'gen']) | (z7 > -3)
P = np.where(use & (q > 0.5))[0]; H = np.where(use & (q <= 0.5) & ish)[0]; N = np.where(use & (q <= 0.5) & ~ish)[0]; N = N if len(N) else H; V = np.where((sp == 'val') & (y >= 0))[0]
print('positives', len(P), 'of them generated', int(gen[P].sum()), 'hard others', len(H), 'others', len(N), 'val', len(V), int((y[V] == 1).sum()), flush=True)
net = Net(a.net).cuda(); qt = torch.tensor(q).cuda(); known = torch.tensor(y >= 0).cuda(); TE = []
for n in filter(None, a.teacher.split('+')): d = torch.load(O / f'{n}.pt'); m = Net(d['kind']); m.load_state_dict({k: v.float() if v.dtype.is_floating_point else v for k, v in d['net'].items()}); TE.append(m.cuda().eval().requires_grad_(False))
if a.init: own = net.state_dict(); net.load_state_dict({k: v.float() if v.dtype.is_floating_point else v for k, v in torch.load(O / f'{a.init}.pt')['net'].items() if k in own})   # (a longer network's first layers fit)
enc = net.enc[0]; nl = len(enc.encoder.layers); G = []
def gr(ps, lr, wd): G.append(dict(params=[p for p in ps if p.requires_grad], lr=lr, base=lr, weight_decay=wd))
gr(net.head.parameters(), a.hlr, 0.0); gr(enc.post_layernorm.parameters(), a.lr, 0.0); gr(list(enc.embeddings.parameters()) + list(enc.pre_layrnorm.parameters()), a.lr * a.decay ** nl, 0.0)
for i, l in enumerate(enc.encoder.layers): gr(l.parameters(), a.lr * a.decay ** (nl - 1 - i), 0.05)
opt = torch.optim.AdamW(G, betas=(0.9, 0.98)); ema = {k: v.detach().clone() for k, v in net.state_dict().items()}; step = 0; ck = O / f'{a.out}.ck'
if ck.exists(): d = torch.load(ck); net.load_state_dict(d['net']); opt.load_state_dict(d['opt']); ema = d['ema']; step = d['step']; print('resumed at', step, flush=True)
rng = np.random.default_rng(a.seed * 1000 + step); np_, nh = int(a.bs * a.pos), int(a.bs * a.hardneg); t0 = time.time(); run = 0.0
net.train()
while step < a.steps:
    if (time.time() - T0) / 60 > a.minutes: break
    pp = np.concatenate([rng.choice(P[~gen[P]], int(np_ * a.real)), rng.choice(P[gen[P]], np_ - int(np_ * a.real))]) if a.real else rng.choice(P, np_)
    i = np.concatenate([pp, rng.choice(H, nh), rng.choice(N, a.bs - np_ - nh)]); i = torch.tensor(i).cuda(); f = min(1, (step + 1) / 200) * 0.5 * (1 + math.cos(math.pi * step / a.steps))
    for g in opt.param_groups: g['lr'] = g['base'] * f
    with torch.no_grad(): v = augment(X[i], a.size)
    if TE:
        with torch.no_grad(), torch.autocast('cuda', torch.bfloat16): tz = torch.stack([m(v).float() for m in TE]).mean(0)
        t = torch.sigmoid(tz); t = torch.where(known[i], torch.where((t - qt[i]).abs() > 0.5, qt[i] * 0.97 + 0.015, 0.7 * t + 0.3 * qt[i]), t)   # (a teacher that contradicts a label by eye is not listened to)
    else: t = qt[i] if a.soft else qt[i] * 0.97 + 0.015
    with torch.autocast('cuda', torch.bfloat16): z = net(v)
    loss = F.binary_cross_entropy_with_logits(z.float(), t); opt.zero_grad(set_to_none=True); loss.backward(); nn.utils.clip_grad_norm_(net.parameters(), 1.0); opt.step(); step += 1; run += (float(loss) - run) * 0.02
    with torch.no_grad():
        k = min(0.998, step / (step + 20))
        for n, p in net.state_dict().items():
            if p.dtype.is_floating_point: ema[n].lerp_(p, 1 - k)
    if step % 500 == 0: print(f'step {step} loss {run:.4f} {step and (time.time() - t0):.0f} s', flush=True)
torch.save(dict(net=net.state_dict(), opt=opt.state_dict(), ema=ema, step=step), ck)
net.load_state_dict(ema); net.eval()
if step >= a.steps: torch.save(dict(net={k: v.half() if v.dtype.is_floating_point else v for k, v in ema.items()}, kind=a.net), O / f'{a.out}.pt'); ck.unlink()
def pool_logits(ix):
    z = []
    with torch.no_grad(), torch.autocast('cuda', torch.bfloat16):
        for k in range(0, len(ix), 512): v = view(X[torch.tensor(ix[k:k + 512]).cuda()], SIDE, a.size); z.append(((net(v) + net(v.flip(3))) / 2).float().cpu())
    return torch.cat(z).numpy()
if len(V):
    z = pool_logits(V); p = 1 / (1 + np.exp(-z)); yv = y[V]
    from sklearn.metrics import roc_auc_score
    print(f'OI val people: AUC {roc_auc_score(yv, p):.4f}; over 0.41: tongue {np.mean(p[yv == 1] > 0.41) * 100:.1f}% of {(yv == 1).sum()}, others {np.mean(p[yv == 0] > 0.41) * 100:.2f}% of {(yv == 0).sum()}', flush=True)
nt = np.where(sp != 'test')[0]
if a.pool: np.savez(O / f'{a.out}_pool.npz', key=KEY[nt], z=pool_logits(nt))
import clipeval; Z = clipeval.score_clips(net, size=a.size); np.savez(O / f'{a.out}_clips.npz', **Z)
for on, off in ((0.3, 0.15), (0.41, 0.21), (0.5, 0.3), (0.6, 0.4), (0.7, 0.5), (0.8, 0.6)): clipeval.report(Z, on, off, full=on == 0.5)
print('finished' if step >= a.steps else 'piece ended', 'step', step, f'{time.time() - T0:.0f} s', flush=True)
