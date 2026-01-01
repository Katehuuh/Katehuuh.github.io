"""GPU job: the EXPORTED network (TongueNet.onnx + TongueNet.q8, as the page loads it) on the measuring clips -> nets/<name>_clips.npz and its table; and against the torch network's logits.
python -I eval_onnx.py <folder with TongueNet.*> <name> [torch net to compare] [on off]"""
import sys as _s, pathlib as _p; _s.path.insert(0, str(_p.Path(__file__).resolve().parent)); from paths import *
import sys, tempfile, shutil; from pathlib import Path; W = WORK; sys.path.insert(0, str(W / 'ortgpu')); import torch
sys.path.insert(1, str(W / 'scripts')); sys.path.insert(2, str(WEBCAM)); import time, math, numpy as np, onnxruntime as ort; T0 = time.time()
import clipeval as ce, tongue_net; from tlib import view
f, name = Path(sys.argv[1]), sys.argv[2]; cmp = sys.argv[3] if len(sys.argv) > 3 else ''; on, off = map(float, sys.argv[4:6]) if len(sys.argv) > 5 else (0.5, 0.3)
t = Path(tempfile.mkdtemp(dir=W / 'tmp')); (t / 'TongueNet.q8').write_bytes(tongue_net.weights(f / 'TongueNet.q8')); shutil.copyfile(f / 'TongueNet.onnx', t / 'TongueNet.onnx')
so = ort.SessionOptions(); so.log_severity_level = 3; s = ort.InferenceSession(str(t / 'TongueNet.onnx'), so, providers=[('CUDAExecutionProvider', dict(gpu_mem_limit=8 << 30)), 'CPUExecutionProvider']); print(s.get_providers()[0], [i.shape for i in s.get_inputs()], flush=True)
class N:
    def __call__(self, v): return torch.tensor(np.concatenate([s.run(None, {'picture': x[None]})[0].reshape(-1) for x in ((v - 0.5) * math.sqrt(2)).float().cpu().numpy()]))
Z = ce.score_clips(N()); np.savez(W / 'nets' / f'{name}_clips.npz', **Z); ce.report(Z, on, off, full=True); del s; shutil.rmtree(t)
if cmp: z = np.load(W / 'nets' / f'{cmp}_clips.npz'); a = np.concatenate([Z[c] for c in Z]); b = np.concatenate([z[c] for c in Z]); m = ~np.isnan(a + b); d = np.abs(a - b)[m]; print(f'against torch {cmp}: {m.sum()} frames, logits differ by {np.median(d):.3f} (median), {np.quantile(d, 0.99):.3f} (99 %), sides of {on} changed on {int(((a > np.log(on / (1 - on))) != (b > np.log(on / (1 - on))))[m].sum())}')
print(f'done {time.time() - T0:.0f} s')
