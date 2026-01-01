"""Packs the tongue models' exported weights (tongue_train.py --export; several: the module averages them) into Web/mwh-webcam.mjs (TONGUE_NET:
float16, base64, each model's layers in TN_SHAPES' order, one model after the other), and checks the module's tongueNet against PyTorch
on samples (node runs the module's <tongue-net> block).
  python -I Tools/webcam/tongue_pack.py <weights.json> [<weights.json> ...] [--module Web/mwh-webcam.mjs] [--check <samples.npz> ...]
(Docs/CYCLE6.md, Webcam tongue and lips)"""
import argparse, base64, json, math, re, subprocess, sys, tempfile, os
from pathlib import Path
import numpy as np
sys.path.insert(0, str(Path(__file__).resolve().parent)); sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
from mwh_path import mwh_path

ORDER = ['c1.weight', 'c1.bias', 'c2.weight', 'c2.bias', 'c3.weight', 'c3.bias', 'f1.weight', 'f1.bias', 'f2.weight', 'f2.bias']

def main():
    ap = argparse.ArgumentParser(); ap.add_argument('weights', nargs='+'); ap.add_argument('--module', default=str(Path(__file__).resolve().parents[2] / 'Web' / 'mwh-webcam.mjs'))
    ap.add_argument('--check', nargs='*', default=[]); ap.add_argument('--bench', action='store_true')
    a = ap.parse_args()
    Ws = [json.load(open(w)) for w in a.weights]
    flat = np.concatenate([np.asarray(W[k], np.float32).ravel() for W in Ws for k in ORDER]).astype('<f2')
    b64 = base64.b64encode(flat.tobytes()).decode('ascii')
    text = Path(a.module).read_bytes().decode('utf-8')   # (as it is, its line ends kept)
    text2, n = re.subn(r"const TONGUE_NET = '[^']*';", lambda m: f"const TONGUE_NET = '{b64}';", text)
    if n != 1: sys.exit('TONGUE_NET not found once in the module')
    if text2 != text:
        Path(a.module).write_bytes(text2.encode('utf-8'))
    print('packed', len(flat), 'weights,', len(b64), 'characters')
    if a.check or a.bench: check(Ws, text2, a.check, a.bench)

def check(Ws, text, files, bench):
    import torch
    from tongue_model import make_net, picture, geo
    nets = []
    for W in Ws:
        net = make_net(); sd = net.state_dict()
        for k in ORDER: sd[k] = torch.tensor(np.asarray(W[k], np.float32).astype(np.float16).astype(np.float32).reshape(sd[k].shape))
        net.load_state_dict(sd); net.eval(); nets.append(net)
    crops, lms = [], []
    for f in files:
        d = np.load(f)
        if 'lm' in d: idx = np.where(d['eye'] > 0)[0][:40]; crops += [d['crop'][i] for i in idx]; lms += [d['lm'][i] for i in idx]
    if not crops and not bench: print('no samples with landmarks to check'); return
    block = re.search(r'// <tongue-net>(.*?)// </tongue-net>', text, re.S).group(1)
    consts = 'const MOUTH = 48, LIPS = 838, LIP_COUNT = 56, EYE_A = 838 + 56, EYE_B = 838 + 86, SQRT2 = Math.SQRT2;\n'
    Path(mwh_path('MWH_TMP')).mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=mwh_path('MWH_TMP')) as tmp:   # (the machine's scratch folder, not the system drive's)
        inp = []
        for c, lm in zip(crops, lms):
            planar = ((c.astype(np.float64) / 255 - 0.5) * math.sqrt(2)).transpose(2, 0, 1).ravel()
            inp.append({'crop': planar.astype(np.float32).tolist(), 'pts': lm.astype(np.float32).ravel().tolist()})
        Path(tmp, 'in.json').write_text(json.dumps(inp))
        js = consts + block + """
const fs = require('fs'); const inp = JSON.parse(fs.readFileSync(process.argv[2], 'utf8'));
const out = inp.map((s) => Array.from(tongueNet(Float32Array.from(s.crop), Float32Array.from(s.pts))));
let ms = null;
if (inp.length) { const c = Float32Array.from(inp[0].crop), p = Float32Array.from(inp[0].pts); for (let i = 0; i < 200; i++) tongueNet(c, p);
  const t = performance.now(); for (let i = 0; i < 2000; i++) tongueNet(c, p); ms = (performance.now() - t) / 2000; }
fs.writeFileSync(process.argv[3], JSON.stringify({ out, ms }));
"""
        Path(tmp, 'run.cjs').write_text(js)
        subprocess.run(['node', str(Path(tmp, 'run.cjs')), str(Path(tmp, 'in.json')), str(Path(tmp, 'out.json'))], check=True)
        res = json.loads(Path(tmp, 'out.json').read_text())
    J = np.array(res['out'], np.float64)
    with torch.no_grad():
        X = torch.tensor(np.array([picture(c) for c in crops])); G = torch.tensor(np.array([geo(l) for l in lms]))
        P = np.mean([np.stack([1 / (1 + np.exp(-o[:, 0])), np.tanh(o[:, 1]), np.tanh(o[:, 2])], 1) for o in (n(X, G).numpy() for n in nets)], 0)
    print(f'module against PyTorch on {len(J)} samples: largest difference {np.abs(J - P).max():.2e}; module {res["ms"]:.3f} ms a call (node, this machine)')

if __name__ == '__main__':
    main()
