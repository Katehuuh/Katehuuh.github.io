"""The webcam's tongue from cycle 7 on (Docs/CYCLE7.md, Tongue): OpenAI's CLIP ViT-B/16 image network (MIT licence; Hugging Face
openai/clip-vit-base-patch16), frozen, and a linear head trained on labelled frames of real people, exported as one ONNX graph that the
webcam module runs on its mouth picture (Web/mwh-webcam.mjs: tongueMap, WARP_WGSL's tongue mode).

  crops   <mouth_data npz> <video> <out.npz> [--scale 1280x720] [--fps 15]
          the 128 x 128 mouth pictures the head is trained on (the module cuts the same: a square 2.2 times the mouth's width round the
          outer lip line's centre, level with the eyes' outer corners, sampled bilinear; Epic's landmarks from Tools/webcam/mouth_data.py)
  embed   <crops folder> <out.npz> [--flip]          CLIP's unit image embedding of every picture (resized to 224), or of its mirror image
  head    <emb.npz> <emb_flip.npz> <labels.json ...> --people <people.json> --out head.npz [--C 1.0]
          the head (logistic regression on the embedding, pictures and mirror images): scored first by folds of whole people
          (people.json: {person: [clips]}; a clip alone is its own person), then trained on every labelled frame
  export  <head.npz> <out TongueClip.onnx>          the graph: the module's crop ((v / 255 - 0.5) sqrt 2, planar RGB, 1 x 3 x 224 x 224) in,
                                                     the tongue's logit out (float16 weights)
  install <TongueClip.onnx> <Content/MwhWebcam>      copies it in and lists it in webcam_assets.json and CREDITS.txt
The model and the embeddings are fetched once from Hugging Face into HF_HOME (set it off the system drive)."""
import argparse, json, math, os, shutil, sys
from pathlib import Path
import numpy as np

HERE = Path(__file__).resolve().parent
LIPS, EYE_A, EYE_B = 838, 838 + 56, 838 + 86
GRID, SIZE = 128, 224
MODEL = 'openai/clip-vit-base-patch16'
CREDIT = ("Tongue: OpenAI's CLIP ViT-B/16 image network (MIT licence, https://github.com/openai/CLIP), with a linear head trained on "
          "frames of Pexels, Wikimedia Commons and public-domain clips (Docs/CYCLE7.md, Tongue).\n")

def align(lm):
    """the 128 grid's map, crop pixel -> picture pixel (the module's tongueMap)"""
    a, b = lm[EYE_A].astype(np.float64), lm[EYE_B].astype(np.float64)
    if b[0] < a[0]: a, b = b, a
    ex = (b - a) / np.hypot(*(b - a))
    o = lm[LIPS:LIPS + 56].astype(np.float64)
    c = o.mean(0); k = 2.2 * np.hypot(*(o[0] - o[28])) / GRID
    ux, uy = ex * k, np.array([-ex[1], ex[0]]) * k
    t = c - ux * (GRID / 2) - uy * (GRID / 2)
    return np.array([[ux[0], uy[0], t[0]], [ux[1], uy[1], t[1]]])

def cmd_crops(a):
    import cv2
    sys.path.insert(0, str(HERE))
    from mouth_data import frames
    lm_all = np.load(a.npz)['lm']
    CR, AA, OK = [], [], []
    for i, img in enumerate(frames(a.video, 0, a.fps, a.scale)):
        if i >= len(lm_all): break
        lm = lm_all[i]
        if np.isnan(lm[0, 0]): CR.append(np.zeros((GRID, GRID, 3), np.uint8)); AA.append(np.zeros((2, 3))); OK.append(False); continue
        A = align(lm)
        CR.append(cv2.warpAffine(img, A, (GRID, GRID), flags=cv2.INTER_LINEAR | cv2.WARP_INVERSE_MAP, borderMode=cv2.BORDER_CONSTANT))
        AA.append(A); OK.append(True)
    np.savez_compressed(a.out, crop=np.array(CR), A=np.array(AA, np.float32), ok=np.array(OK))
    print(Path(a.out).name, len(CR), 'frames', int(np.sum(OK)), 'with a face')

def clip_model():
    import torch
    from transformers import CLIPModel
    return CLIPModel.from_pretrained(MODEL, attn_implementation='eager').eval()

def cmd_embed(a):
    import torch, torch.nn.functional as F
    m = clip_model().cuda().half()
    mean = torch.tensor((0.48145466, 0.4578275, 0.40821073)).view(1, 3, 1, 1).cuda().half(); std = torch.tensor((0.26862954, 0.26130258, 0.27577711)).view(1, 3, 1, 1).cuda().half()
    E, CL, FR = [], [], []
    with torch.no_grad():
        for f in sorted(Path(a.crops).glob('*.npz')):
            x = torch.tensor(np.load(f)['crop']).cuda().permute(0, 3, 1, 2).half() / 255
            if a.flip: x = x.flip(3)
            for k in range(0, len(x), 256):
                b = F.interpolate(x[k:k + 256], size=(SIZE, SIZE), mode='bilinear', align_corners=False, antialias=True)
                e = m.get_image_features(pixel_values=(b - mean) / std); e = e if torch.is_tensor(e) else e.pooler_output
                E.append(F.normalize(e.float(), dim=-1).cpu().numpy())
            CL += [f.stem] * len(x); FR += list(range(len(x)))
    np.savez_compressed(a.out, E=np.concatenate(E).astype(np.float16), clip=np.array(CL), frame=np.array(FR))
    print(a.out, len(CL))

def labels_of(files):
    L = {}
    for f in files:
        for k, v in json.load(open(f)).items():
            if not k.startswith('_'): L[k] = v
    return L

def cmd_head(a):
    from sklearn.linear_model import LogisticRegression
    d, df = np.load(a.emb), np.load(a.emb_flip)
    E, Ef, clip = d['E'].astype(np.float32), df['E'].astype(np.float32), d['clip']
    L = labels_of(a.labels)
    y = np.zeros(len(clip), np.int8)
    for c in np.unique(clip):
        idx = np.where(clip == c)[0]
        for t in L.get(c, {}).get('tongue', []): y[idx[int(t[0]):int(t[1]) + 1]] = 1
        for t in L.get(c, {}).get('ignore', []): y[idx[int(t[0]):int(t[1]) + 1]] = -1
    people = json.load(open(a.people)) if a.people else {}
    person = {c: p for p, cs in people.items() for c in cs}
    groups = sorted({person.get(c, c) for c in np.unique(clip)})
    fold = {g: k % a.folds for k, g in enumerate(groups)}
    F_ = np.array([fold[person.get(c, c)] for c in clip])
    def fit(X, yy):
        mu = X.mean(0); sd = X.std(0) + 1e-6
        r = LogisticRegression(C=a.C, class_weight='balanced', max_iter=5000).fit((X - mu) / sd, yy)
        return (r.coef_[0] / sd).astype(np.float32), np.float32(r.intercept_[0] - (r.coef_[0] * mu / sd).sum())
    sig = lambda z: 1 / (1 + np.exp(-z))
    p = np.zeros(len(y))
    for k in range(a.folds):
        te = F_ == k; tr = (~te) & (y >= 0)
        w, b = fit(np.concatenate([E[tr], Ef[tr]]), np.concatenate([y[tr], y[tr]]))
        p[te] = sig(E[te] @ w + b)
    m = y >= 0
    print(f'out of person ({a.folds} folds of whole people): tongue frames over 0.41 {np.mean(p[m & (y == 1)] > 0.41):.3f}, other frames {np.mean(p[m & (y == 0)] > 0.41):.4f} (single frames, no temporal rule)')
    w, b = fit(np.concatenate([E[m], Ef[m]]), np.concatenate([y[m], y[m]]))
    np.savez(a.out, w=w, b=b)
    print('head ->', a.out)

def cmd_export(a):
    import torch, torch.nn as nn
    h = np.load(a.head)
    m = clip_model()
    class Tongue(nn.Module):
        def __init__(self):
            super().__init__(); self.vm, self.proj = m.vision_model, m.visual_projection
            self.register_buffer('mean', torch.tensor((0.48145466, 0.4578275, 0.40821073)).view(1, 3, 1, 1))
            self.register_buffer('std', torch.tensor((0.26862954, 0.26130258, 0.27577711)).view(1, 3, 1, 1))
            self.register_buffer('w', torch.tensor(h['w'], dtype=torch.float32).view(-1, 1)); self.register_buffer('b', torch.tensor(np.atleast_1d(h['b']), dtype=torch.float32))
        def forward(self, u):
            x = u.to(self.mean.dtype) * (1 / math.sqrt(2)) + 0.5   # (the module's crops: (v / 255 - 0.5) sqrt 2)
            e = self.proj(self.vm(pixel_values=(x - self.mean) / self.std).pooler_output)
            e = e / e.norm(dim=-1, keepdim=True)
            return (e @ self.w + self.b).float()
    net = Tongue().eval().half()
    x = (torch.rand(1, 3, SIZE, SIZE) - 0.5) * math.sqrt(2)
    with torch.no_grad(): ref = float(net(x)[0, 0])
    torch.onnx.export(net, (x,), a.out, input_names=['picture'], output_names=['tongue'], opset_version=17, dynamo=False)
    import onnxruntime as ort
    o = float(ort.InferenceSession(a.out, providers=['CPUExecutionProvider']).run(None, {'picture': x.numpy()})[0].ravel()[0])
    print(a.out, round(os.path.getsize(a.out) / 1e6, 1), 'MB; logit torch', round(ref, 3), 'onnx', round(o, 3))

def cmd_install(a):
    out = Path(a.content)
    shutil.copyfile(a.onnx, out / 'TongueClip.onnx')
    j = json.loads((out / 'webcam_assets.json').read_text(encoding='utf-8'))
    j['sizes']['TongueClip.onnx'] = (out / 'TongueClip.onnx').stat().st_size
    (out / 'webcam_assets.json').write_text(json.dumps(j, indent=1), encoding='utf-8')
    cr = (out / 'CREDITS.txt').read_text(encoding='utf-8')
    if CREDIT not in cr: (out / 'CREDITS.txt').write_text(cr + CREDIT, encoding='utf-8')
    print('installed', j['sizes']['TongueClip.onnx'], 'bytes')

def main():
    ap = argparse.ArgumentParser(); sp = ap.add_subparsers(dest='cmd', required=True)
    p = sp.add_parser('crops'); p.add_argument('npz'); p.add_argument('video'); p.add_argument('out'); p.add_argument('--scale', default=''); p.add_argument('--fps', type=float, default=15)
    p = sp.add_parser('embed'); p.add_argument('crops'); p.add_argument('out'); p.add_argument('--flip', action='store_true')
    p = sp.add_parser('head'); p.add_argument('emb'); p.add_argument('emb_flip'); p.add_argument('labels', nargs='+'); p.add_argument('--people', default='')
    p.add_argument('--out', required=True); p.add_argument('--C', type=float, default=1.0); p.add_argument('--folds', type=int, default=5)
    p = sp.add_parser('export'); p.add_argument('head'); p.add_argument('out')
    p = sp.add_parser('install'); p.add_argument('onnx'); p.add_argument('content')
    a = ap.parse_args()
    {'crops': cmd_crops, 'embed': cmd_embed, 'head': cmd_head, 'export': cmd_export, 'install': cmd_install}[a.cmd](a)

if __name__ == '__main__':
    main()
