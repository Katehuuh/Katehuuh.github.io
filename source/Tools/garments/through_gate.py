"""What shows through the garments: frames recorded with the skin in flat green (mwh.Debug.SkinKey 1) and, when a second garment's colour is keyed, red.
A green (or red) patch that garment surrounds is skin (or the garment under it) coming through.

  python -I Tools/garments/through_gate.py <out.json> <glob of frames> [...] [--min 5] [--most 9000] [--boxes <folder>]

Per frame the connected patches of key-coloured pixels, less the ones that are the limbs, the neck or the feet: a patch counts when it is smaller than --most pixels, has --min at
least, and nothing else than garment lies round it (no background, no larger key patch within 3 px, no face skin). Exit 1 when any frame has one. --boxes: the frames that fail, with a box round each patch."""
import argparse, glob, json, sys
from collections import deque
from pathlib import Path
import numpy as np
from PIL import Image, ImageDraw


def label(mask):
    """4-connected components without scipy: run-length union-find"""
    h, w = mask.shape
    lab = np.zeros((h, w), np.int32)
    parent = [0]

    def find(a):
        while parent[a] != a:
            parent[a] = parent[parent[a]]
            a = parent[a]
        return a
    prev = []
    for y in range(h):
        row = mask[y]
        if not row.any():
            prev = []
            continue
        d = np.diff(np.concatenate(([0], row.view(np.int8), [0])))
        starts, ends = np.flatnonzero(d == 1), np.flatnonzero(d == -1)
        cur = []
        for s, e in zip(starts, ends):
            ids = [i for (a, b, i) in prev if a < e and s < b]
            if ids:
                r = min(find(i) for i in ids)
                for i in ids:
                    parent[find(i)] = r
            else:
                parent.append(len(parent))
                r = len(parent) - 1
            cur.append((s, e, r))
            lab[y, s:e] = r
        prev = cur
    roots = np.array([find(i) for i in range(len(parent))], np.int32)
    return roots[lab]


def background(im):
    """The stage: smooth grey that reaches the picture's edge"""
    r, g, b = im[..., 0], im[..., 1], im[..., 2]
    lum = (r + g + b) // 3
    step = np.maximum(np.abs(np.diff(lum, axis=0, prepend=lum[:1])), np.abs(np.diff(lum, axis=1, prepend=lum[:, :1])))
    lab = label((np.abs(r - g) < 9) & (np.abs(g - b) < 9) & (step < 5))
    edge = np.unique(np.concatenate([lab[0], lab[:, 0], lab[:, -1], lab[-1]]))
    return np.isin(lab, edge[edge > 0])


def check(path, lo, hi, inner):
    im = np.asarray(Image.open(path).convert("RGB")).astype(np.int16)
    r, g, b = im[..., 0], im[..., 1], im[..., 2]
    out = []
    back = background(im)
    keys = [("skin", (g > 24) & (g > 1.6 * r) & (g > 1.6 * b))]
    if inner:
        keys.append(("inner", (r > 30) & (r > 2.2 * g) & (r > 2.2 * b)))
    nails = (r > 90) & (r > 1.5 * g) & (g > 1.6 * b)
    for name, key in keys:
        lab = label(key)
        ids, n = np.unique(lab[lab > 0], return_counts=True)
        for i, c in zip(ids, n):
            if c < lo or c > hi:
                continue
            ys, xs = np.nonzero(lab == i)
            y0, y1, x0, x1 = max(ys.min() - 4, 0), ys.max() + 5, max(xs.min() - 4, 0), xs.max() + 5
            win = lab[y0:y1, x0:x1]
            me = win == i
            ring = me.copy()
            for _ in range(3):
                ring = ring | np.roll(ring, 1, 0) | np.roll(ring, -1, 0) | np.roll(ring, 1, 1) | np.roll(ring, -1, 1)
            ring &= ~me
            # (the stage beside it: a limb's own edge; a nail's orange in it: a finger or a toe)
            if (back[y0:y1, x0:x1] & ring).sum() > 0.1 * ring.sum() or nails[y0:y1, x0:x1].sum() > 3:
                continue
            # (another key patch beside it: the edge of a limb cut by a cuff's shadow, not a hole)
            if ((win > 0) & ring & (win != i)).sum() > 0.15 * ring.sum():
                continue
            out.append({"kind": name, "px": int(c), "x": int(xs.mean()), "y": int(ys.mean()), "box": [int(xs.min()), int(ys.min()), int(xs.max()), int(ys.max())]})
    return out


p = argparse.ArgumentParser()
p.add_argument("out"); p.add_argument("globs", nargs="+")
p.add_argument("--min", type=int, default=5); p.add_argument("--most", type=int, default=9000); p.add_argument("--inner", action="store_true", help="also red: the garment under another, keyed by its colour"); p.add_argument("--boxes", default="")
a = p.parse_args()
res, bad = {}, 0
for f in sorted(x for g in a.globs for x in glob.glob(g)):
    hits = check(f, a.min, a.most, a.inner)
    res[Path(f).name] = hits
    if hits:
        bad += 1
        if a.boxes:
            Path(a.boxes).mkdir(parents=True, exist_ok=True)
            im = Image.open(f).convert("RGB"); d = ImageDraw.Draw(im)
            for h in hits:
                x0, y0, x1, y1 = h["box"]; d.rectangle((x0 - 6, y0 - 6, x1 + 6, y1 + 6), outline=(255, 255, 0))
            im.save(Path(a.boxes) / (Path(f).stem + ".jpg"), quality=88)
Path(a.out).write_text(json.dumps(res, indent=0), encoding="utf-8")
groups = {}
for n, h in res.items():
    k = n.rsplit("_", 1)[0]; q = groups.setdefault(k, [0, 0, 0, 0]); q[0] += 1; q[1] += bool(h); q[2] += sum(x["px"] for x in h if x["kind"] == "skin"); q[3] += sum(x["px"] for x in h if x["kind"] == "inner")
for k, q in sorted(groups.items()):
    print(f"{k}: frames {q[0]} with patches {q[1]} skin px {q[2]} inner px {q[3]}")
print(f"{len(res)} frames, {bad} with something through a garment")
sys.exit(1 if bad else 0)
