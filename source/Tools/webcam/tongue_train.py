"""Trains the tongue model (tongue_model.py) on tongue_data.py's samples (Docs/CYCLE6.md, Webcam tongue and lips): our rendered characters
and permitted real footage, with the pictures varied (light, colour, blur, noise, a shifted, scaled, turned or mirrored cut) as a webcam
would vary them. --folds K: K trainings, each leaving out a K-th of the real people (whole people, never frames of one person on both
sides), scored on the people left out; then (--export) one training on all of it, exported for the module.
  python -I Tools/webcam/tongue_train.py <samples folder or files...> [--folds 4] [--epochs 30] [--export weights.json] [--seed 1]
  [--real-only] [--no-render] [--out report.json]"""
import argparse, json, sys, time
from pathlib import Path
import numpy as np
import torch
import torch.nn.functional as F
sys.path.insert(0, str(Path(__file__).resolve().parent))
from tongue_model import make_net, export, temporal, MIRROR

def load(paths):
    files = []
    for p in paths:
        p = Path(p)
        files += sorted(p.rglob('*.npz')) if p.is_dir() else [p]
    keys = ['big', 'crop', 'geo', 'y', 'ud', 'lr', 'dmask', 'w', 'group', 'frame']
    parts = {k: [] for k in keys}; src = []
    for f in files:
        d = np.load(f)
        if not len(d['y']): continue
        for k in keys: parts[k].append(d[k])
        src += [f.stem] * len(d['y'])
    D = {k: np.concatenate(v) for k, v in parts.items()}
    D['src'] = np.array(src)
    D['render'] = np.array(['render' in str(f) for f in files for _ in range(len(np.load(f)['y']))])
    return D

def to_dev(D, dev):
    """The pictures and lip lines on the device once (uint8 pictures: 96 x 96 for the varied cuts, 48 x 48 as the module cuts them)"""
    if '_t' not in D:
        D['_t'] = dict(big=torch.tensor(D['big'], device=dev), crop=torch.tensor(D['crop'], device=dev), geo=torch.tensor(D['geo'], device=dev),
                       lr=torch.tensor(D['lr'], device=dev))
    return D['_t']

MIRROR_T = None

def picture_t(x):
    """x: B x 3 x 48 x 48 in 0..1 -> B x 3 x 24 x 24, as tongue_model.picture"""
    x = F.avg_pool2d(x, 2)
    x = x - x.mean((2, 3), keepdim=True)
    return x / (x.pow(2).mean((1, 2, 3), keepdim=True).sqrt() + 0.02)

def augment_t(T, b, gen, dev):
    """A batch of varied training pictures (48 x 48 cut from the 96 x 96 square: shifted, scaled, turned, sometimes from fewer pixels; its
    light and colour varied, noise, half of them mirrored with their lip line and direction), as the module's input"""
    global MIRROR_T
    B = len(b)
    img = T['big'][b].permute(0, 3, 1, 2).float() / 255
    U = lambda lo, hi, *s: lo + (hi - lo) * torch.rand(*(s or (B,)), device=dev, generator=gen)
    s = U(0.9, 1.12); a = U(-8, 8) * 3.14159265 / 180; tx, ty = U(-6, 6) / 48, U(-6, 6) / 48
    th = torch.stack([torch.stack([torch.cos(a) / s, -torch.sin(a) / s, tx], 1), torch.stack([torch.sin(a) / s, torch.cos(a) / s, ty], 1)], 1)
    grid = F.affine_grid(th, (B, 3, 96, 96), align_corners=False)
    img = F.grid_sample(img, grid, mode='bilinear', padding_mode='reflection', align_corners=False)
    small = torch.rand(B, device=dev, generator=gen) < 0.35   # (a small face: fewer pixels under the mouth)
    if small.any():
        k = int(torch.randint(14, 40, (1,), device=dev, generator=gen))
        img[small] = F.interpolate(F.interpolate(img[small], size=k, mode='area'), size=96, mode='bilinear', align_corners=False)
    x = F.interpolate(img, size=48, mode='bilinear', align_corners=False)
    x = (x * U(0.85, 1.15, B, 3, 1, 1)).clamp(0, 1)                      # white balance
    x = x.clamp(1e-4, 1) ** U(0.7, 1.4, B, 1, 1, 1)                      # exposure
    x = x * U(0.6, 1.3, B, 1, 1, 1)
    x = x + torch.randn(x.shape, device=dev, generator=gen) * U(0, 0.03, B, 1, 1, 1)
    x = x.clamp(0, 1)
    g = T['geo'][b] + torch.randn(T['geo'][b].shape, device=dev, generator=gen) * 0.004
    lr = T['lr'][b].clone()
    flip = torch.rand(B, device=dev, generator=gen) < 0.5
    if MIRROR_T is None: MIRROR_T = torch.tensor(MIRROR, device=dev)
    x[flip] = x[flip].flip(3)
    gm = g[flip].view(-1, 28, 2)[:, MIRROR_T].clone(); gm[..., 0] = -gm[..., 0]; g[flip] = gm.reshape(-1, 56)
    lr[flip] = -lr[flip]
    return picture_t(x), g, lr

def batches(D, idx, rng, bs, aug, dev='cpu', gen=None):
    T = to_dev(D, dev)
    idx = rng.permutation(idx)
    for i in range(0, len(idx), bs):
        b = idx[i:i + bs]; bt = torch.tensor(b, device=dev)
        if aug: X, G, L = augment_t(T, bt, gen, dev)
        else: X, G, L = picture_t(T['crop'][bt].permute(0, 3, 1, 2).float() / 255), T['geo'][bt], T['lr'][bt]
        yield b, X, G, L

NET = {}
LR = 3e-3
RENDER_W = 0.1
RENDER_NEG_W = 0.5
POS_POW = 0.5

def train(D, idx, epochs, seed, dev):
    torch.manual_seed(seed); rng = np.random.default_rng(seed); gen = torch.Generator(device=dev); gen.manual_seed(seed)
    net = make_net(**NET).to(dev); opt = torch.optim.AdamW(net.parameters(), LR, weight_decay=1e-3)
    sched = torch.optim.lr_scheduler.OneCycleLR(opt, LR, total_steps=epochs * ((len(idx) + 255) // 256))
    y = D['y']; pos = (y[idx] == 1).sum(); neg = (y[idx] == 0).sum()
    # (each source counts about as much as its people: a real person's frames weigh more than a rendered character's)
    # (a rendered tongue out is labelled from its controls, not seen: it weighs less than a rendered mouth without one)
    wsrc = np.where(D['render'], np.where(D['y'] == 1, RENDER_W, RENDER_NEG_W), 1.0).astype(np.float32)
    # (and each real person about alike: a long clip's frames weigh less each)
    groups, inv, counts = np.unique(D['group'][idx], return_inverse=True, return_counts=True)
    gw = np.ones(len(D['y']), np.float32); gw[idx] = np.sqrt(np.median(counts) / counts[inv])
    wsrc = wsrc * np.where(D['render'], 1.0, gw)
    ema = torch.optim.swa_utils.AveragedModel(net, multi_avg_fn=torch.optim.swa_utils.get_ema_multi_avg_fn(0.995))   # (the weights averaged over the last steps: steadier)
    for ep in range(epochs):
        net.train(); tot = 0
        for b, X, G, L in batches(D, idx, rng, 256, True, dev, gen):
            o = net(X, G)
            yb = torch.tensor(y[b], device=dev); wb = torch.tensor(D['w'][b] * wsrc[b], device=dev)
            wb = wb * torch.where(yb == 1, torch.tensor(neg / max(pos, 1), device=dev) ** POS_POW, torch.tensor(1.0, device=dev))
            loss = (F.binary_cross_entropy_with_logits(o[:, 0], yb, reduction='none') * wb).mean()
            dm = torch.tensor(D['dmask'][b], device=dev)
            ud = torch.tensor(D['ud'][b], device=dev)
            loss = loss + ((torch.tanh(o[:, 1]) - ud) ** 2 * dm * (yb == 1)).mean() + ((torch.tanh(o[:, 2]) - L) ** 2 * dm * (yb == 1)).mean()
            opt.zero_grad(); loss.backward(); opt.step(); sched.step(); ema.update_parameters(net); tot += float(loss) * len(b)
        if ep % 10 == 9 or ep == epochs - 1: print(f'  epoch {ep + 1} loss {tot / len(idx):.4f}', flush=True)
    return ema.module

@torch.no_grad()
def predict(net, D, idx, dev):
    net.eval(); P = np.zeros((len(D['y']), 3), np.float32)
    for b, X, G, L in batches(D, np.sort(idx), np.random.default_rng(0), 512, False, dev):
        o = net(X, G).cpu().numpy(); P[b, 0] = 1 / (1 + np.exp(-o[:, 0])); P[b, 1:] = np.tanh(o[:, 1:])
    return P

def score(D, P, idx):
    """Per source: frames with the tongue shown (the temporal rule over the source's frames in order) among the tongue frames and the others"""
    rows = {}
    for s in np.unique(D['src'][idx]):
        j = np.sort(idx[D['src'][idx] == s]); j = j[np.argsort(D['frame'][j])]
        shown = temporal(P[j, 0]); y = D['y'][j]
        rows[s] = dict(tongue=int((y == 1).sum()), hit=float(shown[y == 1].mean()) if (y == 1).any() else None,
                       other=int((y == 0).sum()), false=float(shown[y == 0].mean()) if (y == 0).any() else None,
                       p_hit=float((P[j, 0][y == 1] > 0.5).mean()) if (y == 1).any() else None, p_false=float((P[j, 0][y == 0] > 0.5).mean()) if (y == 0).any() else None)
    return rows

def main():
    ap = argparse.ArgumentParser(); ap.add_argument('samples', nargs='+'); ap.add_argument('--folds', type=int, default=0)
    ap.add_argument('--epochs', type=int, default=30); ap.add_argument('--export', default=''); ap.add_argument('--seed', type=int, default=1)
    ap.add_argument('--no-render', action='store_true'); ap.add_argument('--out', default='')
    ap.add_argument('--holdout', nargs='*', default=[], help='samples never trained on, scored with the exported model')
    ap.add_argument('--net', default='{}', help='make_net arguments (JSON), for experiments: the module has the defaults'); ap.add_argument('--lr', type=float, default=3e-3)
    ap.add_argument('--render-weight', type=float, default=0.1, help='a rendered tongue-out sample: its weight against a real one')
    ap.add_argument('--pos-pow', type=float, default=0.5, help='the tongue frames weigh (others / tongue frames) to this power')
    ap.add_argument('--render-neg-weight', type=float, default=0.5, help='a rendered sample without the tongue out: its weight')
    a = ap.parse_args()
    global NET, LR, RENDER_W, RENDER_NEG_W, POS_POW; NET = json.loads(a.net); LR = a.lr; RENDER_W = a.render_weight; RENDER_NEG_W = a.render_neg_weight; POS_POW = a.pos_pow
    dev = 'cuda' if torch.cuda.is_available() else 'cpu'
    D = load(a.samples)
    use = np.where(D['y'] >= 0)[0]
    if a.no_render: use = use[~D['render'][use]]
    print('samples', len(use), 'tongue', int((D['y'][use] == 1).sum()), 'rendered', int(D['render'][use].sum()), 'device', dev)
    report = {}
    if a.folds:
        real = sorted(set(D['group'][use][~D['render'][use]]))
        rng = np.random.default_rng(a.seed); rng.shuffle(real)
        fold_of = {g: k % a.folds for k, g in enumerate(real)}
        allP = np.zeros((len(D['y']), 3), np.float32); tested = []
        for k in range(a.folds):
            test_groups = {g for g, f in fold_of.items() if f == k}
            te = use[np.isin(D['group'][use], list(test_groups))]
            tr = use[~np.isin(D['group'][use], list(test_groups))]
            print(f'fold {k}: train {len(tr)}, test {len(te)} ({sorted(test_groups)})', flush=True)
            net = train(D, tr, a.epochs, a.seed + k, dev)
            P = predict(net, D, te, dev); allP[te] = P[te]; tested.append(te)
        te = np.concatenate(tested)
        report['folds'] = score(D, allP, te)
        if a.out: np.savez(a.out.replace('.json', '_p.npz'), p=allP[te], src=D['src'][te], frame=D['frame'][te], y=D['y'][te])
        pc = lambda v: '      ' if v is None else '%5.1f%%' % (100 * v)
        for s, r in sorted(report['folds'].items()):
            print(f"  {s:>12}: tongue {r['tongue']:4d} shown {pc(r['hit'])} (frames over 0.5: {pc(r['p_hit'])})  |  other {r['other']:4d} shown {pc(r['false'])} ({pc(r['p_false'])})")
        tot = lambda k, n: sum((r[k] or 0) * r[n] for r in report['folds'].values()) / max(1, sum(r[n] for r in report['folds'].values()))
        print(f"  all: tongue shown {pc(tot('hit', 'tongue'))}, other shown {pc(tot('false', 'other'))}")
    pc = lambda v: '      ' if v is None else '%5.1f%%' % (100 * v)
    if a.export:
        net = train(D, use, a.epochs, a.seed, dev)
        export(net.cpu(), a.export); print('exported', a.export)
        if a.holdout:
            H = load(a.holdout); hi = np.where(H['y'] >= 0)[0]
            P = predict(net.to(dev), H, hi, dev); report['holdout'] = score(H, P, hi)
            np.savez(a.export.replace('.json', '_hold.npz'), p=P[hi], src=H['src'][hi], frame=H['frame'][hi], y=H['y'][hi])
            for s, r in sorted(report['holdout'].items()):
                print(f"  held out {s:>10}: tongue {r['tongue']:4d} shown {pc(r['hit'])}  |  other {r['other']:4d} shown {pc(r['false'])}")
            ht = lambda k, n: sum((r[k] or 0) * r[n] for r in report['holdout'].values()) / max(1, sum(r[n] for r in report['holdout'].values()))
            print(f"  held out all: tongue shown {pc(ht('hit', 'tongue'))}, other shown {pc(ht('false', 'other'))}")
    if a.out: json.dump(report, open(a.out, 'w'), indent=1)

if __name__ == '__main__':
    main()
