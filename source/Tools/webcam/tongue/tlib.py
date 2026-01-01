"""Shared torch parts: the stored pictures on the GPU, the module-like crop with changes (augment), the networks."""
import sys as _s, pathlib as _p; _s.path.insert(0, str(_p.Path(__file__).resolve().parent)); from paths import *
import os, sys, json, math
from pathlib import Path
os.environ.setdefault('HF_HOME', str(WORK / 'hf'))
sys.path.insert(0, str(Path(__file__).parent))
import numpy as np, torch, torch.nn as nn, torch.nn.functional as F
W = WORK; C7 = (TMP / "c7tongue")
WIDE, STORE, SIDE, SIZE = 1.8, 208, 1.25, 224
MEAN = torch.tensor((0.48145466, 0.4578275, 0.40821073)).view(1, 3, 1, 1); STD = torch.tensor((0.26862954, 0.26130258, 0.27577711)).view(1, 3, 1, 1)
HF7 = str(C7 / 'cache' / 'hf')

def shards(folder): return sorted(p for p in Path(folder).glob('*.npz') if '.tmp' not in p.name)
CACHE = Path(mwh_path('MWH_TONGUE_CACHE', True) or WORK / 'cache')      # the real photos' crops in one file (mk_cache.py); the generated sets are read from the work folder
def _cached(S, dev):
    j = json.load(open(CACHE / 'pool.json')); m = np.load(CACHE / 'meta.npz'); N = [p for p in S if not p.stem.isdigit()]; assert [p.stem for p in S if p.stem.isdigit()] == j['parts']; D = [np.load(p) for p in N]; n0 = len(m['id']); n = n0 + sum(len(d['id']) for d in D)
    X = torch.empty((n, STORE, STORE, 3), dtype=torch.uint8, device=dev); f = np.memmap(CACHE / 'pool.u8', np.uint8, 'r', shape=(n0, STORE, STORE, 3))
    for k in range(0, n0, 1024): X[k:min(n0, k + 1024)] = torch.from_numpy(np.array(f[k:k + 1024])).to(dev)
    ID, KEY, U, MW, a = m['id'].tolist(), m['key'].tolist(), [m['U']], [m['mw']], n0
    for p, d in zip(N, D): k = len(d['id']); X[a:a + k] = torch.from_numpy(d['crop']).to(dev); a += k; lm = d['lm']; ID += d['id'].tolist(); KEY += [f'{p.stem}:{i}' for i in range(k)]; U.append(d['U']); MW.append(np.hypot(*(lm[:, 3] - lm[:, 31]).T) / d['U'])
    return X, np.array(ID), np.array(KEY), np.concatenate(U), np.concatenate(MW)

def load_pool(parts=None, dev='cuda'):
    """-> crops (N x 208 x 208 x 3 uint8 on dev), id, part, idx, U, lips' width over U"""
    S = [p for p in shards(W / 'pool' / 'faces') if parts is None or p.stem in parts]
    if parts is None and (CACHE / 'pool.json').exists(): return _cached(S, dev)
    n = [np.load(p)['id'].shape[0] for p in S]; X = torch.empty((sum(n), STORE, STORE, 3), dtype=torch.uint8, device=dev); ID, KEY, U, MW = [], [], [], []; a = 0
    for p, k in zip(S, n):
        if not k: continue
        d = np.load(p); X[a:a + k] = torch.from_numpy(d['crop']).to(dev); a += k
        lm = d['lm']; ID += d['id'].tolist(); KEY += [f'{p.stem}:{i}' for i in range(k)]; U.append(d['U']); MW.append(np.hypot(*(lm[:, 3] - lm[:, 31]).T) / d['U'])
    return X, np.array(ID), np.array(KEY), np.concatenate(U), np.concatenate(MW)

def view(x, side=SIDE, size=SIZE, shift=None, rot=None, asp=None, flip=None):
    """x: B x 208 x 208 x 3 uint8 -> B x 3 x size x size in 0..1: a square of `side` U (a number or one per picture), moved by shift (U), turned, squeezed, mirrored"""
    B = len(x); dv = x.device; one = torch.ones(B, device=dv)
    s = (side if torch.is_tensor(side) else one * side) / WIDE; r = rot if rot is not None else one * 0; ax = asp if asp is not None else one; f = one if flip is None else torch.where(flip, -one, one)
    c, n = torch.cos(r), torch.sin(r); sx = s * ax * f; tx = shift[:, 0] * 2 / WIDE if shift is not None else one * 0; ty = shift[:, 1] * 2 / WIDE if shift is not None else one * 0
    th = torch.stack([torch.stack([sx * c, -s * n, tx], 1), torch.stack([sx * n, s * c, ty], 1)], 1)
    g = F.affine_grid(th, (B, 3, size, size), align_corners=False)
    return F.grid_sample(x.permute(0, 3, 1, 2).float() / 255, g, mode='bilinear', padding_mode='zeros', align_corners=False)

def U_(B, a, b, dv): return torch.rand(B, device=dv) * (b - a) + a
def augment(x, size=SIZE, strong=1.0):
    B, dv = len(x), x.device
    pick = lambda p: torch.rand(B, device=dv) < p
    side = SIDE * torch.exp(U_(B, -0.22, 0.22, dv)); rot = U_(B, -0.3, 0.3, dv) * (pick(0.7)).float(); shift = torch.randn(B, 2, device=dv).clamp(-2, 2) * 0.045
    asp = torch.where(pick(0.4), torch.exp(U_(B, -0.12, 0.45, dv)), torch.ones(B, device=dv))
    v = view(x, side, size, shift, rot, asp, pick(0.5))
    # a poor camera: fewer pixels
    for lo, hi, p in ((26, 48, 0.12), (48, 110, 0.2)):
        m = pick(p)
        if m.any():
            k = int(torch.randint(lo, hi, (1,))); w = F.interpolate(v[m], size=(k, k), mode='bilinear', antialias=True, align_corners=False)
            v = v.clone(); v[m] = F.interpolate(w, size=(size, size), mode='bilinear', align_corners=False)
    # light: exposure, gamma, contrast, colour of the lamp, saturation, a light from one side, noise
    e = torch.where(pick(0.6), torch.exp(U_(B, -1.1, 0.5, dv)), torch.ones(B, device=dv)).view(-1, 1, 1, 1); g = torch.exp(torch.randn(B, 1, 1, 1, device=dv) * 0.2)
    col = torch.exp(torch.randn(B, 3, 1, 1, device=dv) * 0.12 * strong); v = (v.clamp(0, 1) ** g) * e * col
    mu = v.mean((2, 3), keepdim=True); v = (v - mu) * torch.exp(torch.randn(B, 1, 1, 1, device=dv) * 0.18) + mu
    gr = v.mean(1, keepdim=True); v = gr + (v - gr) * U_(B, 0.35, 1.45, dv).view(-1, 1, 1, 1)
    yy, xx = torch.meshgrid(torch.linspace(-1, 1, size, device=dv), torch.linspace(-1, 1, size, device=dv), indexing='ij'); an = U_(B, 0, 6.2832, dv).view(-1, 1, 1, 1)
    v = v * (1 + (pick(0.35).float() * U_(B, 0, 0.6, dv)).view(-1, 1, 1, 1) * (xx * torch.cos(an) + yy * torch.sin(an)))
    nz = (pick(0.5).float() * U_(B, 0, 0.06, dv)).view(-1, 1, 1, 1); k = int(torch.randint(1, 4, (1,)))
    v = v + F.interpolate(torch.randn(B, 3, size // k, size // k, device=dv), size=(size, size), mode='nearest') * nz
    # something over a part of the picture (a hand, a cup, hair), away from the middle
    m = pick(0.12)
    if m.any():
        cx, cy = U_(B, -1, 1, dv).view(-1, 1, 1, 1), U_(B, -1, 1, dv).view(-1, 1, 1, 1); h = U_(B, 0.15, 0.4, dv).view(-1, 1, 1, 1); far = (cx.abs() + h > 0.9) | (cy.abs() + h > 0.9)
        box = ((xx - cx).abs() < h) & ((yy - cy).abs() < h) & m.view(-1, 1, 1, 1) & far; v = torch.where(box, torch.rand(B, 3, 1, 1, device=dv).expand_as(v), v)
    # small things over the middle as well, in both classes: a strip of paper, a straw, a finger (narrow, never as wide as a tongue)
    m = pick(0.16)
    if m.any():
        an = U_(B, -0.9, 0.9, dv).view(-1, 1, 1, 1); x0, y0 = U_(B, -0.3, 0.3, dv).view(-1, 1, 1, 1), U_(B, -0.15, 0.25, dv).view(-1, 1, 1, 1); hw = (U_(B, 0.03, 0.13, dv) + (pick(0.35).float() * U_(B, 0.03, 0.1, dv))).view(-1, 1, 1, 1); ln = U_(B, 0.1, 1.2, dv).view(-1, 1, 1, 1)
        du, dw = (xx - x0) * torch.cos(an) - (yy - y0) * torch.sin(an), (xx - x0) * torch.sin(an) + (yy - y0) * torch.cos(an); on = (du.abs() < hw) & (dw > 0) & (dw < ln) & m.view(-1, 1, 1, 1)
        pale = torch.rand(B, 1, 1, 1, device=dv) < 0.6; c0 = torch.where(pale, 0.6 + 0.4 * torch.rand(B, 1, 1, 1, device=dv).expand(B, 3, 1, 1), torch.rand(B, 3, 1, 1, device=dv)); v = torch.where(on, c0 * (0.85 + 0.15 * torch.cos(dw * 3)), v)
    return (torch.round(v.clamp(0, 1) * 255) / 255)

class Net(nn.Module):
    """a CLIP picture tower, whole or its first layers, and one number out. x: 0..1"""
    def __init__(self, kind):
        super().__init__(); from transformers import CLIPVisionModel, CLIPVisionConfig
        self.kind = kind; name, _, k = kind.partition('/'); k = int(k) if k else 0
        src = {'b16': ('openai/clip-vit-base-patch16', HF7), 'l14': ('openai/clip-vit-large-patch14', None), 't39': ('wkcn/TinyCLIP-ViT-39M-16-Text-19M-YFCC15M', HF7), 't8': ('wkcn/TinyCLIP-ViT-8M-16-Text-3M-YFCC15M', HF7)}[name]
        self.v = CLIPVisionModel.from_pretrained(src[0], cache_dir=(src[1] + r'\hub') if src[1] else None, attn_implementation='sdpa')
        enc = self.v.vision_model if hasattr(self.v, 'vision_model') else self.v
        if k: enc.encoder.layers = enc.encoder.layers[:k]
        d = enc.config.hidden_size; self.head = nn.Linear(d, 1); nn.init.normal_(self.head.weight, std=0.01); nn.init.zeros_(self.head.bias)
        self.register_buffer('mean', MEAN.clone()); self.register_buffer('std', STD.clone()); self.enc = [enc]
    def feat(self, x): return self.v(pixel_values=(x - self.mean) / self.std).pooler_output
    def forward(self, x): return self.head(self.feat(x))[:, 0]
