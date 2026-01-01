"""The cycle-4 tongue check (Web/mwh-webcam.mjs: mouthStats, Tongue) on mouth_data.py's npz, number for number: per frame the lip-coloured
area against the neutral frames' (rel), the dark share, the raw score and the control after the hold and the easing. Importable
(stats, CheapTongue) for the tongue model's tools (Docs/CYCLE6.md, Webcam tongue and lips).
  python -I Tools/webcam/tongue_sim.py <data.npz> [--calib FIRST COUNT] [--fps 15] [--out values.npy]"""
import argparse, math
import numpy as np

MOUTH, BINS, LIPS, N_L, EYE_A, EYE_B = 48, 32, 838, 56, 838 + 56, 838 + 86
TONGUE = dict(lo=1.8, hi=2.3, maxDark=0.15, hold=3, minEye=40, tau=0.08)

def lip_poly(lm):
    o = lm[LIPS:LIPS + N_L].astype(np.float64)
    c = o.mean(0); side = 2 * np.hypot(*(o[0] - o[28]))
    m = [side / MOUTH, 0, c[0] - side / 2, 0, side / MOUTH, c[1] - side / 2]
    return o, m

def stats(crop, lm):
    """[0] the area inside the outer lip line over the eyes' distance squared, [1..] luminance bins inside it, [1+BINS..] the pale ones"""
    o, m = lip_poly(lm)
    px = (o[:, 0] - m[2]) / m[0]; py = (o[:, 1] - m[5]) / m[4]
    x, y = o[:, 0], o[:, 1]
    area = abs(np.dot(x, np.roll(y, -1)) - np.dot(np.roll(x, -1), y)) / 2
    eye = np.hypot(*(lm[EYE_A] - lm[EYE_B]))
    out = np.zeros(1 + 2 * BINS)
    out[0] = area / eye ** 2
    c = crop.astype(np.float64) / 255
    for r in range(MOUTH):
        xs = []
        for k in range(N_L):
            j = (k + 1) % N_L
            if (py[k] > r) != (py[j] > r): xs.append(px[k] + (r - py[k]) * (px[j] - px[k]) / (py[j] - py[k]))
        xs.sort()
        for s in range(0, len(xs) - 1, 2):
            for cc in range(max(0, math.ceil(xs[s])), min(MOUTH - 1, math.floor(xs[s + 1])) + 1):
                R, G, B = c[r, cc]
                b = max(0, min(BINS - 1, int((0.299 * R + 0.587 * G + 0.114 * B) * BINS)))
                out[1 + b] += 1
                hi, lo = max(R, G, B), min(R, G, B)
                if hi - lo < 0.25 * hi: out[1 + BINS + b] += 1
    return out

class CheapTongue:
    def __init__(self): self.cal = []; self.ylip = 0; self.mass0 = 0; self.up = 0; self.on = False; self.value = 0; self.rel = 0; self.raw = 0; self.dark = 0
    def measure(self, s):
        allp = dark = pale = 0
        for b in range(BINS):
            y = (b + 0.5) / BINS; n = s[1 + b]; allp += n
            if y < 0.5 * self.ylip: dark += n
            elif y > 1.1 * self.ylip: pale += s[1 + BINS + b]
        return (s[0] * (1 - (dark + pale) / allp), dark / allp) if allp else (0, 1)
    def finish(self):
        cal = self.cal; self.cal = []
        if len(cal) < 3: self.mass0 = 0; return
        h = np.sum([s[1:1 + BINS] for s in cal], 0); total = h.sum(); acc = 0; b = 0
        while b < BINS - 1 and acc + h[b] < total / 2: acc += h[b]; b += 1
        self.ylip = (b + 0.5) / BINS
        m = sorted(self.measure(s)[0] for s in cal); self.mass0 = m[len(m) >> 1]
    def update(self, s, eye, dt):
        if s is not None and self.mass0 > 0:
            mass, dark = self.measure(s); self.rel = mass / self.mass0; self.dark = dark
            T = TONGUE
            self.raw = min(1, max(0, (self.rel - T['lo']) / (T['hi'] - T['lo']))) if eye >= T['minEye'] and dark <= T['maxDark'] else 0
            self.up = self.up + 1 if self.raw >= 0.5 else 0
            if self.up >= T['hold']: self.on = True
            elif self.raw < 0.25: self.on = False
        self.value += ((self.raw if self.on else 0) - self.value) * min(1, dt / TONGUE['tau'])
        return self.value

def run(d, calib=(0, 15), fps=15):
    lm, crop, eye = d['lm'], d['crop'], d['eye']
    n = len(lm); S = [None] * n
    for i in range(n):
        if eye[i] > 0: S[i] = stats(crop[i], lm[i])
    t = CheapTongue()
    t.cal = [S[i] for i in range(calib[0], min(n, calib[0] + calib[1])) if S[i] is not None]
    t.finish()
    rel, dark, raw, val = (np.zeros(n) for _ in range(4))
    for i in range(n):
        val[i] = t.update(S[i], eye[i], 1 / fps); rel[i], dark[i], raw[i] = t.rel, t.dark, t.raw
    return dict(rel=rel, dark=dark, raw=raw, value=val, mass0=t.mass0, ylip=t.ylip, stats=S)

if __name__ == '__main__':
    ap = argparse.ArgumentParser(); ap.add_argument('npz'); ap.add_argument('--calib', type=int, nargs=2, default=[0, 15])
    ap.add_argument('--fps', type=float, default=15); ap.add_argument('--out', default='')
    a = ap.parse_args()
    r = run(np.load(a.npz), a.calib, a.fps)
    print('ylip', round(r['ylip'], 3), 'mass0', round(r['mass0'], 4), 'frames over 0.3:', int((r['value'] > 0.3).sum()), 'of', len(r['value']))
    if a.out: np.save(a.out, r['value'])
