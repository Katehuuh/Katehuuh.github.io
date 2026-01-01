"""The tongue model (Docs/CYCLE6.md, Webcam tongue and lips): its inputs exactly as Web/mwh-webcam.mjs makes them, the network, its
temporal rule, and its export to the module. Imported by tongue_train.py and tongue_eval.py.

Inputs per head-network frame: the module's 48 x 48 mouth picture (mouthMap: the outer lip line's centre, twice the mouth's width, not
turned), averaged 2 x 2 to 24 x 24, each channel less its mean, all over their spread; and the outer lip line (every second of its 56 points)
about its centre, turned level with the eyes' outer corners and over their distance (56 numbers). Outputs: the tongue out (a logit), its
direction up (+) / down (-) and to the picture's right (+) / left (-) (the face's own left: tongueLeft), each tanh."""
import json, math
import numpy as np

LIPS, N_L, EYE_A, EYE_B = 838, 56, 838 + 56, 838 + 86
GEO = 56
MIRROR = [(28 - k) % N_L for k in range(0, N_L, 2)]   # (the lip line's point k seen in a mirror is point 28 - k: as indices of the even points)
MIRROR = [m // 2 for m in MIRROR]

def geo(lm):
    """The outer lip line, every second point, about its centre, level with the eyes' outer corners, over their distance: 56 numbers"""
    lm = np.asarray(lm, np.float64)
    p1, p2 = lm[EYE_A], lm[EYE_B]
    if p2[0] < p1[0]: p1, p2 = p2, p1
    ex = p2 - p1; s = math.hypot(*ex); c, sn = ex / s
    lips = lm[LIPS:LIPS + N_L]
    d = lips[::2] - lips.mean(0)
    x = (d[:, 0] * c + d[:, 1] * sn) / s; y = (-d[:, 0] * sn + d[:, 1] * c) / s
    return np.stack([x, y], 1).ravel().astype(np.float32)

def geo_mirror(g):
    p = g.reshape(-1, 2)[MIRROR].copy(); p[:, 0] = -p[:, 0]
    return p.ravel()

def picture(crop48):
    """crop48: 48 x 48 x 3 (0..255) -> 3 x 24 x 24, as the module computes it"""
    x = np.asarray(crop48, np.float32) / 255
    x = x.reshape(24, 2, 24, 2, 3).mean((1, 3))
    x = x - x.mean((0, 1), keepdims=True)
    x = x / (np.sqrt((x * x).mean()) + 0.02)
    return np.ascontiguousarray(x.transpose(2, 0, 1))

def make_net(c1=8, c2=16, c3=16, hidden=32, use_geo=True, drop=0.2):
    """The module's network (its sizes are TN_SHAPES there); the arguments are for experiments only"""
    import torch.nn as nn, torch
    class Net(nn.Module):
        def __init__(self):
            super().__init__()
            self.c1 = nn.Conv2d(3, c1, 3, padding=1); self.c2 = nn.Conv2d(c1, c2, 3, padding=1); self.c3 = nn.Conv2d(c2, c3, 3, padding=1)
            self.f1 = nn.Linear(c3 * 9 + GEO, hidden); self.f2 = nn.Linear(hidden, 3)
            self.pool = nn.MaxPool2d(2); self.drop = nn.Dropout(drop); self.use_geo = use_geo
        def forward(self, x, g):
            r = torch.relu
            x = self.pool(r(self.c1(x))); x = self.pool(r(self.c2(x))); x = self.pool(r(self.c3(x)))
            h = r(self.f1(torch.cat([x.flatten(1), g if self.use_geo else torch.zeros_like(g)], 1)))
            return self.f2(self.drop(h))
    return Net()

def export(net, path):
    """The weights for the module (JSON: each layer's weights flattened as PyTorch keeps them, rounded to 5 significant figures)"""
    sd = {k: v.detach().cpu().numpy() for k, v in net.state_dict().items()}
    out = {k: [float(f'{x:.5g}') for x in v.ravel()] for k, v in sd.items()}
    json.dump(out, open(path, 'w'), separators=(',', ':'))

# The temporal rule (the module's TongueNet.update): the probability eased over the head network's frames; on after `hold` measurements
# over `on`, off under `off`
RULE = dict(on=0.6, off=0.4, hold=2, ema=0.5)   # (TONGUE in the module)

def temporal(prob, rule=RULE):
    out = np.zeros(len(prob)); s = 0.0; up = 0; on = False
    for i, p in enumerate(prob):
        if np.isnan(p): out[i] = 0; continue
        s = p if i == 0 else rule['ema'] * p + (1 - rule['ema']) * s
        up = up + 1 if s >= rule['on'] else 0
        if up >= rule['hold']: on = True
        elif s < rule['off']: on = False
        out[i] = 1 if on else 0
    return out
