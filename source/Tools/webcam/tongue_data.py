"""The tongue model's samples (Docs/CYCLE6.md, Webcam tongue and lips) from mouth_data.py's npz files and their labels, one samples file per
source: big (96 x 96 x 3, for the augmentation), crop (48 x 48 x 3: the module's), geo (56), y (1 the tongue out, 0 not, -1 left out), ud, lr
(the tongue's direction, -1..1) and dmask (1 where the direction is known), w (the sample's weight), group (the person or the character).
  python -I Tools/webcam/tongue_data.py frames <data.npz> <out.npz> --group G [--tongue a b [side] ...] [--ignore a b ...] [--every k] [--neg-every k]
  python -I Tools/webcam/tongue_data.py labels <labels.json> <npz folder> <out folder>        (frames for each clip of a labels file)
  python -I Tools/webcam/tongue_data.py render <render folder> <out.npz>                     (a render_tongue.py run: frames.npz and the SCRIPT poses)
  python -I Tools/webcam/tongue_data.py photos <data.npz> <index.json> <out.npz> --y 1|0 [--drop n ...] [--keep n ...]   (photos_data.py's npz)"""
import argparse, json, re, sys
from pathlib import Path
import numpy as np
sys.path.insert(0, str(Path(__file__).resolve().parent))
from tongue_model import geo

SIDE = {'l': -0.8, 'r': 0.8, 'c': 0.0}

def pack(d, keep, y, ud, lr, dm, w, group, out):
    keep = np.asarray(keep)
    G = np.array([geo(d['lm'][i]) for i in keep], np.float32) if len(keep) else np.zeros((0, 56), np.float32)
    Path(out).parent.mkdir(parents=True, exist_ok=True)
    np.savez_compressed(out, big=d['big'][keep], crop=d['crop'][keep], geo=G, y=np.asarray(y, np.float32)[keep], ud=np.asarray(ud, np.float32)[keep],
                        lr=np.asarray(lr, np.float32)[keep], dmask=np.asarray(dm, np.float32)[keep], w=np.asarray(w, np.float32)[keep],
                        group=np.array([group] * len(keep)), frame=keep)
    y = np.asarray(y)[keep]
    print(Path(out).name, 'samples', len(keep), 'tongue', int((y == 1).sum()), 'other', int((y == 0).sum()), 'left out', int((y < 0).sum()))

def frames(d, tongue, ignore, every, neg_every, group, out):
    n = len(d['eye']); y = np.zeros(n); lr = np.zeros(n); dm = np.zeros(n)
    for t in tongue:
        a, b = int(t[0]), int(t[1]); y[a:b + 1] = 1
        if len(t) > 2 and t[2] in SIDE: lr[a:b + 1] = SIDE[t[2]]; dm[a:b + 1] = 0.5   # (a side by eye: the left-right only, half weight)
    for a, b in ignore: y[int(a):int(b) + 1] = -1
    keep = [i for i in range(n) if d['eye'][i] > 0 and (i % (every if y[i] != 0 else neg_every) == 0)]
    pack(d, keep, y, np.zeros(n), lr, dm, np.ones(n), group, out)

def main():
    ap = argparse.ArgumentParser(); sub = ap.add_subparsers(dest='cmd')
    f = sub.add_parser('frames'); f.add_argument('npz'); f.add_argument('out'); f.add_argument('--group', required=True)
    f.add_argument('--tongue', nargs='+', action='append', default=[]); f.add_argument('--ignore', nargs=2, type=int, action='append', default=[])
    f.add_argument('--every', type=int, default=1); f.add_argument('--neg-every', type=int, default=1)
    l = sub.add_parser('labels'); l.add_argument('labels'); l.add_argument('folder'); l.add_argument('out')
    r = sub.add_parser('render'); r.add_argument('folder'); r.add_argument('out'); r.add_argument('--skip', type=float, default=300); r.add_argument('--tail', type=float, default=60)
    p = sub.add_parser('photos'); p.add_argument('npz'); p.add_argument('index'); p.add_argument('out'); p.add_argument('--y', type=int, required=True)
    p.add_argument('--drop', type=int, nargs='*', default=[]); p.add_argument('--keep', type=int, nargs='*', default=None)
    a = ap.parse_args()
    if a.cmd == 'frames':
        frames(np.load(a.npz), a.tongue, a.ignore, a.every, a.neg_every, a.group, a.out)
    elif a.cmd == 'labels':
        L = json.load(open(a.labels)); Path(a.out).mkdir(parents=True, exist_ok=True)
        for clip, v in L.items():
            if clip.startswith('_'): continue
            frames(np.load(Path(a.folder) / f'{clip}.npz'), v['tongue'], v['ignore'], 1, 1 if v['tongue'] else 2, clip, str(Path(a.out) / f'{clip}.npz'))
    elif a.cmd == 'render':
        render(Path(a.folder), a.out, a.skip, a.tail)
    elif a.cmd == 'photos':
        d = np.load(a.npz); n = len(d['eye'])
        keep = [i for i in range(n) if d['eye'][i] > 0 and i not in a.drop and (a.keep is None or i in a.keep)]
        pack(d, keep, np.full(n, a.y), np.zeros(n), np.zeros(n), np.zeros(n), np.ones(n), Path(a.npz).stem, a.out)

def render(folder, out, skip, tail):
    """Each recorded frame's pose: the SCRIPT pose shown since at least `skip` ms and still `tail` ms before the next one (the poses are
    written on the page's clock when solved; the game shows them a frame or two later)"""
    rec = json.loads((folder / 'rec.json').read_text())
    poses = []
    for line in (folder / 'console.log').read_text(encoding='utf-8', errors='replace').splitlines():
        m = re.search(r'WEBCAM SCRIPT (\{.*\})', line)
        if m: poses.append(json.loads(m.group(1)))
    d = np.load(folder / 'frames.npz')
    # (each frame's time on the page's clock: the recording's start plus its time in the video, read at 15 a second by mouth_data.py)
    ts = rec['t0'] + d['frame'] * 1000.0 / 15
    starts = np.array([p['t'] for p in poses])
    n = len(ts); y = np.full(n, -1.0); ud = np.zeros(n); lr = np.zeros(n); dm = np.zeros(n)
    for i, t in enumerate(ts):
        k = np.searchsorted(starts, t, side='right') - 1
        if k < 0 or k + 1 >= len(poses): continue
        if t - starts[k] < skip or starts[k + 1] - t < tail: continue
        p = poses[k]
        if p['kind'] == 2:
            # (the tongue past the lips on our characters, by eye on the pose sheets: out 0.6 or more, the jaw open 0.3 to 0.75 (a jaw
            # opened wider swallows the tongue in the dark of the mouth), the tip not raised behind the upper lip; the other poses with the
            # tongue out are left out)
            sure = p.get('out', 0) >= 0.6 and 0.3 <= p.get('jaw', 0) <= 0.75 and p.get('up', 0) <= 0.4
            y[i] = 1 if sure else -1
            ud[i] = p.get('up', 0); lr[i] = p.get('left', 0); dm[i] = 1 if sure else 0
        else:
            y[i] = 0
    keep = [i for i in range(n) if d['eye'][i] > 0 and y[i] >= 0]
    pack(d, keep, y, ud, lr, dm, np.ones(n), f"{rec.get('preset')}_{rec.get('env')}", out)

if __name__ == '__main__':
    main()
