"""The webcam's tongue network of cycle 8 (Docs/CYCLE8_TONGUE.md): a small picture network (TinyCLIP ViT-39M/16, MIT licence) that reads the mouth and gives one
number, the logit of a tongue that is out; trained by Tools/webcam/tongue/train.py on photos of many people and on generated ones.

  export  <net.pt> <out folder>            TongueNet.onnx (the graph; its small tensors in float16) and TongueNet.q8 (the large ones, 8 bits a number
                                           with a scale a row; Web/mwh-webcam.mjs tongueWeights makes float16 of them again), checked against torch
  install <folder> <Content/MwhWebcam> [--keep-old]   copies both in, lists them in webcam_assets.json and CREDITS.txt; cycle 7's TongueClip.onnx
                                           is taken out unless --keep-old (then ?mwhcam_tongue=old can compare the two). After stage_assets.py, which
                                           makes the two lists (a later run of it keeps the tongue's lines)
  check   <Content/MwhWebcam>              the folder as the page will find it: every listed file there with its size, the tongue's network listed and credited, the
                                           module the one of Web/. Ends with an error if not: the last step before a cook
net.pt: {'net': state dict, 'kind': 't39' | 't8' | 'b16/<layers>'} as the trainer writes it. The CLIP configuration is read from Hugging Face's cache (HF_HOME)."""
import argparse, json, math, os, shutil, struct, sys, tempfile
from pathlib import Path
import numpy as np

SIZE, Q8, GRAPH = 224, 'TongueNet.q8', 'TongueNet.onnx'
_DATA = ("trained further on photos of Open Images V7 (labels CC BY 4.0, Google LLC; photos CC BY 2.0, the labelled ones listed in Tools/webcam/tongue_photos.json) and on "
         "generated pictures of people who do not exist (Z-Image-Turbo, Apache 2.0)")
_TINY = ("Tongue: the image network of TinyCLIP {} (Microsoft, MIT licence, https://github.com/microsoft/Cream/tree/main/TinyCLIP), " + _DATA +
         "; its teacher was made from OpenAI's CLIP ViT-B/16 (MIT licence, https://github.com/openai/CLIP).\n")
CREDIT = {'t39': _TINY.format('ViT-39M/16'), 't8': _TINY.format('ViT-8M/16'), 'b16': "Tongue: the first layers of OpenAI's CLIP ViT-B/16 image network (MIT licence, https://github.com/openai/CLIP), " + _DATA + '.\n'}
SRC = {'b16': 'openai/clip-vit-base-patch16', 't39': 'wkcn/TinyCLIP-ViT-39M-16-Text-19M-YFCC15M', 't8': 'wkcn/TinyCLIP-ViT-8M-16-Text-3M-YFCC15M'}

def build(kind, state=None):
    import torch, torch.nn as nn
    from transformers import CLIPConfig, CLIPVisionModel
    name, _, k = kind.partition('/')
    cfg = CLIPConfig.from_pretrained(SRC[name]).vision_config
    if k: cfg.num_hidden_layers = int(k)
    cfg._attn_implementation = 'eager'
    class Net(nn.Module):
        def __init__(self):
            super().__init__(); self.v = CLIPVisionModel(cfg); self.head = nn.Linear(cfg.hidden_size, 1)
            self.register_buffer('mean', torch.tensor((0.48145466, 0.4578275, 0.40821073)).view(1, 3, 1, 1)); self.register_buffer('std', torch.tensor((0.26862954, 0.26130258, 0.27577711)).view(1, 3, 1, 1))
        def forward(self, u):   # (the module's crops: (v / 255 - 0.5) sqrt 2)
            x = u.to(self.mean.dtype) * (1 / math.sqrt(2)) + 0.5
            return self.head(self.v(pixel_values=(x - self.mean) / self.std).pooler_output).float()
    net = Net()
    if state is not None: net.load_state_dict({k: v.float() if v.dtype.is_floating_point else v for k, v in state.items()})
    return net.eval()

def quantize(w):
    """rows of int8 and a float32 scale each (the row's largest number at 127)"""
    s = np.abs(w).max(1) / 127; s[s == 0] = 1
    return np.clip(np.round(w / s[:, None]), -127, 127).astype(np.int8), s.astype(np.float32)

def cmd_export(a):
    import torch, onnx, onnxruntime as ort
    from onnx import TensorProto, numpy_helper
    d = torch.load(a.net, map_location='cpu'); net = build(d['kind'], d['net']); out = Path(a.out); out.mkdir(parents=True, exist_ok=True)
    torch.manual_seed(1); X = (torch.rand(6, 3, SIZE, SIZE) - 0.5) * math.sqrt(2)
    for i in range(3): X[i] = torch.nn.functional.interpolate(X[i:i + 1, :, :7, :7], size=(SIZE, SIZE), mode='bicubic')[0]   # (soft pictures beside noise)
    with torch.no_grad(): ref = np.array([float(net(x[None])[0, 0]) for x in X])
    with tempfile.TemporaryDirectory(dir=out) as t:
        torch.onnx.export(net.half(), (X[:1],), t + '/a.onnx', input_names=['picture'], output_names=['tongue'], opset_version=17, dynamo=False)
        m = onnx.load(t + '/a.onnx'); head, blob, at, err = [], [], 0, []
        for w in m.graph.initializer:
            v = numpy_helper.to_array(w)
            if w.data_type != TensorProto.FLOAT16 or v.size < 4096: continue
            f = v.astype(np.float32).reshape(v.shape[0], -1); q, s = quantize(f); err.append(np.abs(q * s[:, None] - f).max() / np.abs(f).max())
            head.append(dict(name=w.name, rows=f.shape[0], cols=f.shape[1], at=at)); blob.append((s, q)); n = f.size
            w.ClearField('raw_data'); w.ClearField('int32_data'); w.data_location = TensorProto.EXTERNAL; del w.external_data[:]
            for k, x in (('location', Q8), ('offset', at * 2), ('length', n * 2)): e = w.external_data.add(); e.key, e.value = k, str(x)
            at += n
        # (the places in the file depend on the header's length, which holds them: written with fixed width)
        def header(base):
            p = base
            for h, (s, q) in zip(head, blob): h['scales'] = p; p += s.nbytes; h['data'] = p; p += q.nbytes
            return json.dumps(dict(count=at, kind=d['kind'], tensors=head), separators=(',', ':')).encode()
        n = len(header(10 ** 6)) + 64; h = header(8 + n); assert len(h) <= n; h = h.ljust(n)
        with open(out / Q8, 'wb') as f:
            f.write(b'MWQ8' + struct.pack('<I', n) + h)
            for s, q in blob: f.write(s.tobytes()); f.write(q.tobytes())
        onnx.save(m, str(out / GRAPH))
        # the check: the graph with the weights made float16 as the module makes them
        Path(t, Q8).write_bytes(weights(out / Q8)); shutil.copyfile(out / GRAPH, t + '/' + GRAPH)
        so = ort.SessionOptions(); so.log_severity_level = 3
        ss = ort.InferenceSession(t + '/' + GRAPH, so, providers=['CPUExecutionProvider']); o = np.array([ss.run(None, {'picture': x[None].numpy()})[0].ravel()[0] for x in X]); del ss
    print(f'{GRAPH} {os.path.getsize(out / GRAPH) / 1e3:.0f} KB, {Q8} {os.path.getsize(out / Q8) / 1e6:.1f} MB, {len(head)} tensors, {len(m.graph.node)} nodes; logits torch', np.round(ref, 2), '8 bits', np.round(o, 2))

def weights(path):
    """the .q8 file as the float16 bytes of the graph's external data (what the module's tongueWeights gives)"""
    b = Path(path).read_bytes(); assert b[:4] == b'MWQ8'; n = struct.unpack('<I', b[4:8])[0]; h = json.loads(b[8:8 + n]); out = np.zeros(h['count'], np.float16)
    for t in h['tensors']:
        s = np.frombuffer(b, np.float32, t['rows'], t['scales']); q = np.frombuffer(b, np.int8, t['rows'] * t['cols'], t['data']).reshape(t['rows'], t['cols'])
        out[t['at']:t['at'] + q.size] = (q.astype(np.float32) * s[:, None]).astype(np.float16).ravel()
    return out.tobytes()

def cmd_install(a):
    out = Path(a.content); j = json.loads((out / 'webcam_assets.json').read_text(encoding='utf-8')); c = (out / 'CREDITS.txt').read_text(encoding='utf-8')
    for n in (GRAPH, Q8): shutil.copyfile(Path(a.folder) / n, out / n); j['sizes'][n] = (out / n).stat().st_size
    old = [l for l in c.splitlines(True) if l.startswith('Tongue:')]
    if not a.keep_old:
        j['sizes'].pop('TongueClip.onnx', None); (out / 'TongueClip.onnx').unlink(missing_ok=True)
        for l in old: c = c.replace(l, '')
    b = (out / Q8).read_bytes(); credit = CREDIT[json.loads(b[8:8 + struct.unpack('<I', b[4:8])[0]])['kind'].split('/')[0]]
    if credit not in c: c += credit
    (out / 'webcam_assets.json').write_text(json.dumps(j, indent=1), encoding='utf-8'); (out / 'CREDITS.txt').write_text(c, encoding='utf-8')
    print('installed', {n: j['sizes'][n] for n in (GRAPH, Q8)}, 'old network', 'kept' if 'TongueClip.onnx' in j['sizes'] else 'out')

def cmd_check(a):
    out = Path(a.content); bad = []; S = json.loads((out / 'webcam_assets.json').read_text(encoding='utf-8'))['sizes']; c = (out / 'CREDITS.txt').read_text(encoding='utf-8')
    for n, size in S.items():
        if not (out / n).is_file() or (out / n).stat().st_size != size: bad.append(f'{n}: listed with {size} bytes, ' + (f'{(out / n).stat().st_size} in the folder' if (out / n).is_file() else 'not in the folder'))
    for n in (GRAPH, Q8):
        if n not in S: bad.append(f'{n}: not listed in webcam_assets.json (the page would start without a tongue, or with the old network)')
    if (out / Q8).is_file():
        b = (out / Q8).read_bytes(); kind = json.loads(b[8:8 + struct.unpack('<I', b[4:8])[0]])['kind']
        if CREDIT[kind.split('/')[0]] not in c: bad.append('CREDITS.txt: the tongue network is not credited')
    if ('TongueClip.onnx' in S) != (out / 'TongueClip.onnx').is_file(): bad.append('TongueClip.onnx: in the folder or in the list, not in both')
    if ('TongueClip.onnx' in S) != ("ViT-B/16 image network (MIT licence, https://github.com/openai/CLIP), with a linear head" in c): bad.append("CREDITS.txt: cycle 7's network credited without its file, or the file without its credit")
    lf = lambda p: p.read_bytes().replace(b'\r\n', b'\n')   # (a checkout may have other line ends)
    web = Path(__file__).resolve().parents[2] / 'Web' / 'mwh-webcam.mjs'
    if not (out / web.name).is_file() or lf(out / web.name) != lf(web): bad.append(f'{web.name}: not the one of Web/ (stage_assets.py copies it)')
    print('\n'.join(bad) if bad else f'complete: {len(S)} files, the tongue {(S[GRAPH] + S[Q8]) / 1e6:.1f} MB' + (", cycle 7's network beside it" if 'TongueClip.onnx' in S else ''))
    sys.exit(1 if bad else 0)

def main():
    ap = argparse.ArgumentParser(); sp = ap.add_subparsers(dest='cmd', required=True)
    p = sp.add_parser('export'); p.add_argument('net'); p.add_argument('out')
    p = sp.add_parser('install'); p.add_argument('folder'); p.add_argument('content'); p.add_argument('--keep-old', action='store_true')
    p = sp.add_parser('check'); p.add_argument('content')
    a = ap.parse_args(); {'export': cmd_export, 'install': cmd_install, 'check': cmd_check}[a.cmd](a)

if __name__ == '__main__':
    main()
