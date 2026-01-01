"""The page against Python, on the people of mk_people_y4m.py (in no training, middling answers). The run: webcam_test.html?scenario=crops&kind=tongue&every=400&count=90&body=0 with
tmp/people.y4m as the fake camera (Tools/webcam/run_cam_page.ps1), mirrored as in the game or with &mirror=0 (then --plain here). Its console.log holds the pictures the page's shader made, each
with the map it was cut by and the network's logit for it. Three things are judged apart:
  1. the shader: the picture against OpenCV's, cut from the clip's frame by the same map (grey levels: the mean, of which the PNG's rounding is 0.25, and the worst single pixel)
  2. the network: the logit on the GPU, weights unpacked in the worker, against onnxruntime's on the CPU for OpenCV's picture. These answers are chosen to be middling: a picture off by up to one
     level at random moves them by 0.12 (median) and 0.48 (most), half precision by 0.01, a wrong picture by 0.3 to 1.9 (median). So the median is judged, and the largest only roughly
  3. the place: the map against the training's rule (geom.square) on Python's own landmarks (size, turn, shift). Some of these faces have no steady landmarks, so the median counts; a face
     Python's detector does not find has none (NaN) and is left out here, by name
Probabilities of trained faces prove nothing here: a picture 28 % too small or moved by 0.15 face sizes gives them the same 0.01 or 0.99. The limits are therefore also put to pictures and places
wrong on purpose, and each of those has to break every limit it touches (the picture's on three quarters of the people at least: two of the photos are black and white, red and blue can be
swapped there). CPU, about 1 GB. python -I page_check.py <console.log> <folder with TongueNet.onnx, TongueNet.q8> [--plain]        ends with an error when a limit is broken"""
import sys as _s, pathlib as _p; _s.path.insert(0, str(_p.Path(__file__).resolve().parent)); from paths import *
import sys, json, re, base64, math, numpy as np, cv2
from page_net import Net, by_map, map_of, clip_pictures; from geom import unit
LEVELS, PIXEL, LOGIT, LOGIT1, PLACE = 0.5, 5, 0.15, 0.6, np.array([0.01, 0.5, 0.01])      # 1: every picture's mean and worst pixel; 2: the median of all pictures and every one's; 3: the medians (share, degrees, face sizes)
d = np.load(WORK / 'tmp' / 'people.npz'); plain = '--plain' in sys.argv; RGB = clip_pictures(WORK / 'tmp' / 'people.y4m'); RGB, LM, N = (RGB, d['lm'], len(RGB)) if plain else (np.ascontiguousarray(RGB[:, :, ::-1]), d['lm2'], len(RGB))
assert N == len(LM), 'people.y4m and people.npz are not of one making'; KNOWN = [i for i in range(N) if np.isfinite(LM[i]).all()]
net = Net(sys.argv[2]); crops, F = [], []
for l in open(sys.argv[1], encoding='utf-8', errors='replace'):
    m = re.search(r'CROP \d+ t=\d+ map=(\[[^\]]+\]) logit=(\S+) data:image/png;base64,([A-Za-z0-9+/=]+)', l)
    if m: crops.append((json.loads(m[1]), float(m[2]), cv2.imdecode(np.frombuffer(base64.b64decode(m[3]), np.uint8), cv2.IMREAD_COLOR)[:, :, ::-1].astype(np.float32))); continue
    if 'WEBCAM TONGUE' in l: print(l[l.index('WEBCAM TONGUE'):].strip())
    m = re.search(r'WEBCAM F (\{.*\})', l)
    if m:
        try: F.append(json.loads(m[1]))
        except ValueError: pass
v = np.array([f['ms']['total'] for f in F]); s = (F[-1]['t'] - F[0]['t']) / 1000; print(f'{len(crops)} pictures; {len(F)} frames in {s:.0f} s ({len(F) / s:.1f} a second), the worker {np.median(v):.1f} ms a frame (median), {np.quantile(v, 0.95):.1f} (95 %)')
grey = lambda a, b: float(np.abs(a - b).mean()); worst = lambda a, b: float(np.abs(a - b).max())
def place(m):
    """a map's square: its side, turn (degrees) and centre in the frame"""
    return math.hypot(m[0], m[3]) * 144, math.degrees(math.atan2(m[3], m[0])), np.array([m[0] * 72 + m[1] * 72 + m[2], m[3] * 72 + m[4] * 72 + m[5]])
def off(m, lm): (a, r, c), (A, R, C) = place(m), place(map_of(lm)); return a / A - 1, (r - R + 180) % 360 - 180, float(np.hypot(*(c - C))) / unit(lm)
P = {}; last = None
for m, z, x in crops:      # (whose picture it is: the frame that gives it by its own map. The first after a change of person may be cut by the last one's landmarks: left out)
    g = [grey(cv2.resize(by_map(RGB[i], m), (56, 56), interpolation=cv2.INTER_AREA), cv2.resize(x, (56, 56), interpolation=cv2.INTER_AREA)) for i in range(N)]; i = int(np.argmin(g))
    if i == last: P.setdefault(i, []).append((m, z, x))
    last = i
bad = 0; G, X, Z, O = [], [], [], []
for i in range(N):
    if i not in P: print(f'  person {i:2}: no picture'); bad += 1; continue
    R = [by_map(RGB[i], m) for m, _, _ in P[i]]; g = max(grey(r, x) for r, (_, _, x) in zip(R, P[i])); w = max(worst(r, x) for r, (_, _, x) in zip(R, P[i])); zp = np.array([z for _, z, _ in P[i]]); zn = np.array([net(r) for r in R]); k = int(np.abs(zp - zn).argmax()); o = np.median([off(m, LM[i]) for m, _, _ in P[i]], 0) if i in KNOWN else None
    ok = g <= LEVELS and w <= PIXEL and abs(zp[k] - zn[k]) <= LOGIT1; bad += not ok; G.append(g); X.append(w); Z += np.abs(zp - zn).tolist()
    if o is not None: O.append(np.abs(o))
    print(f'  person {i:2}: {len(R)} pictures, {g:.2f} grey levels at most, one pixel {w:.0f} | logit page {zp[k]:+.2f}, python {zn[k]:+.2f} | ' + (f'size {o[0] * 100:+.1f} %, turn {o[1]:+.2f}, shift {o[2]:.3f}' if o is not None else 'no landmarks of Python\'s: its place is not judged') + ('' if ok else '   <-- over a limit'))
if len(O) < 0.75 * N: print(f'FAIL: the place can be judged on {len(O)} of {N} people only'); sys.exit(1)
O = np.array(O); med = np.median(O, 0); far = not (med <= PLACE).all(); net_off = not (np.median(Z) <= LOGIT)      # (so written that a NaN fails)
print(f'1. shader: {max(G):.2f} grey levels at most (median {np.median(G):.2f}), one pixel {max(X):.0f}; 2. network: logits {max(Z):.3f} apart at most (median {np.median(Z):.3f}); 3. place, median and most: size {med[0] * 100:.2f} % {O[:, 0].max() * 100:.1f} %, turn {med[1]:.2f} {O[:, 1].max():.2f}, shift {med[2]:.4f} {O[:, 2].max():.3f}')
n = len(KNOWN); print(f'wrong on purpose (of the {n} people with landmarks: how many pictures pass limit 1; how far the logits are apart in the median, to stay under {LOGIT}; does the place pass limit 3?):'); weak = 0
WRONG = {'size 0.9 for 1.25': dict(side=0.9), 'size 1.15': dict(side=1.15), 'size 1.35': dict(side=1.35), 'turned 5 degrees': dict(turn=5), 'shifted 0.05 down': dict(shift=(0, 0.05)), 'shifted 0.15 left': dict(shift=(-0.15, 0)), 'red and blue swapped': 'swap', 'mirrored': 'flip'}
for name, kw in WRONG.items():
    a = 0; B, W = [], []
    for i in KNOWN:
        r = by_map(RGB[i], map_of(LM[i])); m = map_of(LM[i], **kw) if isinstance(kw, dict) else None; x = by_map(RGB[i], m) if m is not None else np.ascontiguousarray(r[:, :, ::-1] if kw == 'swap' else r[:, ::-1]); a += grey(r, x) <= LEVELS; B.append(abs(net(x) - net(r))); W.append(np.abs(off(m, LM[i])) if m is not None else (9, 9, 9))
    p = bool((np.median(W, 0) <= PLACE).all()); b = float(np.median(B)); seen = a <= n // 4 and b > LOGIT and not p; weak += not seen; print(f'  {name:22} {a:2} pictures; logits {b:.2f}; the place {"PASSES" if p else "fails" if isinstance(kw, dict) else "is not touched"}{"" if seen else "   <-- not noticed"}')
print('PASS' if not (bad or weak or far or net_off) else f'FAIL: {bad} people over a limit, {weak} kinds of wrong ones not noticed' + (', the logits off in the median' if net_off else '') + (', the place off in the median' if far else '')); sys.exit(1 if bad or weak or far or net_off else 0)
