"""Small patches of skin through a garment: frames recorded with the skin in flat green (mwh.Debug.SkinKey 1), any outfit (a top alone, a bottom alone, both).

  python -I Tools/garments/patch_gate.py <out.json> <glob of frames> [...] [--min 6] [--most 2500] [--ring 4] [--same 0.85] [--boxes <folder>] [--quiet]

through_gate.py asks that nothing but garment lies round a patch and so counts the skin between a hem and the underwear, or cannot be used when a leg or the
trunk is bare by design. Here a patch counts when it is small (--min to --most pixels), the ring of --ring pixels round it holds no stage and no other key
patch (under 3 % each) and is ONE cloth: --same of the ring's pixels have the ring's median colour (its chromaticity, and its lightness within a wide band:
folds shade a cloth). Skin between two garments, skin beside the stage (a limb's edge) and skin that joins the bare skin below a hem do not count: a patch
inside one garment does; nor does a patch with bare skin within --near pixels (its own edge) or with greenish pixels round it (skin in the shade).
A finger or a toe (a nail's colour in the box) is skipped, and a slit no wider than two pixels (a placket's or a vent's opening) is
told apart as a sliver and not counted unless --slivers. Exit 1 when any frame has one. --boxes: the frames that fail, a box round
each patch, and a x4 cut-out of each beside it."""
import argparse, glob, json, sys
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


def check(path, lo, hi, ring_px, same, near_px=8, edge=1):
    im = np.asarray(Image.open(path).convert("RGB")).astype(np.int16)
    r, g, b = im[..., 0], im[..., 1], im[..., 2]
    out = []
    back = None
    key = (g > 24) & (g > 1.6 * r) & (g > 1.6 * b)
    nails = (r > 90) & (r > 1.5 * g) & (g > 1.6 * b)
    lab = label(key)
    ids, n = np.unique(lab[lab > 0], return_counts=True)
    h, w = key.shape
    # (the bare skin: key patches too large to be a patch through cloth)
    size = np.zeros(int(lab.max()) + 1, np.int64)
    size[ids] = n
    large = size[lab] > hi
    # (the same with a looser green: a bare back in bright light washes out to the key's threshold, specks of it pass and none of them is large)
    pale = label((g > 24) & (g > 1.3 * r) & (g > 1.3 * b))
    pale_size = np.bincount(pale.ravel())
    for i, c in zip(ids, n):
        if c < lo or c > hi:
            continue
        ys, xs = np.nonzero(lab == i)
        m = ring_px + edge + 1
        y0, y1, x0, x1 = max(ys.min() - m, 0), min(ys.max() + m + 1, h), max(xs.min() - m, 0), min(xs.max() + m + 1, w)
        # (a patch cut by the picture's edge is not judged)
        if ys.min() <= 1 or xs.min() <= 1 or ys.max() >= h - 2 or xs.max() >= w - 2:
            continue
        if pale_size[pale[ys[0], xs[0]]] > hi:
            continue
        win = lab[y0:y1, x0:x1]
        me = win == i
        ring = me.copy()
        for _ in range(ring_px + edge - 1):
            grown = ring.copy()
            grown[1:] |= ring[:-1]; grown[:-1] |= ring[1:]; grown[:, 1:] |= ring[:, :-1]; grown[:, :-1] |= ring[:, 1:]
            ring = grown
        # (the innermost pixel round the patch is the two surfaces' blend: left out)
        # (--edge: a page's frames are JPEGs, whose colour runs a few pixels over an edge: more pixels left out there, and the ring as wide beyond them)
        near = me.copy()
        for _ in range(edge):
            grown = near.copy()
            grown[1:] |= near[:-1]; grown[:-1] |= near[1:]; grown[:, 1:] |= near[:, :-1]; grown[:, :-1] |= near[:, 1:]
            near = grown
        ring &= ~near
        total = int(ring.sum())
        if total < 8:
            continue
        if back is None:
            back = background(im)
        if (back[y0:y1, x0:x1] & ring).sum() > 0.03 * total:
            continue
        # (bare skin beside it, within --near pixels: the patch is that skin's own edge under a hem or a cuff, or a piece of it a shadow or a strand of hair
        # cut off; another small patch beside it is the same fault in two parts)
        n = near_px
        if large[max(ys.min() - n, 0):ys.max() + n + 1, max(xs.min() - n, 0):xs.max() + n + 1].any():
            continue
        # (a slit no wider than two pixels is an opening's edge, a placket's or a vent's: told apart, not counted)
        core = me.copy()
        shrunk = core.copy()
        shrunk[1:] &= core[:-1]; shrunk[:-1] &= core[1:]; shrunk[:, 1:] &= core[:, :-1]; shrunk[:, :-1] &= core[:, 1:]
        sliver = not shrunk.any()
        # (the cloth round it: the ring less any key pixel and the pixel beside one, which is the two surfaces' blend)
        kw = win > 0
        kd = kw.copy()
        for _ in range(edge):
            grown = kd.copy()
            grown[1:] |= kd[:-1]; grown[:-1] |= kd[1:]; grown[:, 1:] |= kd[:, :-1]; grown[:, :-1] |= kd[:, 1:]
            kd = grown
        cloth = ring & ~kd
        if cloth.sum() < 8:
            continue
        # (a nail's colour: a finger or a toe. Where most of the cloth round it has that colour, it is the cloth's: every patch in the orange Swing Dress was taken for a toe)
        nail = nails[y0:y1, x0:x1]
        if nail.sum() > 3 and (nail & cloth).sum() < 0.5 * cloth.sum():
            continue
        # (skin in the shade beside it, greenish but under the key's threshold: skin beside skin)
        wr, wg, wb = r[y0:y1, x0:x1], g[y0:y1, x0:x1], b[y0:y1, x0:x1]
        if ((wg > wr + 8) & (wg > wb + 8) & cloth).sum() > 0.15 * cloth.sum():
            continue
        px = im[y0:y1, x0:x1][cloth].astype(np.float64)
        s = px.sum(1) + 1.0
        chroma = px[:, :2] / s[:, None]
        med = np.median(chroma, 0); lum = s / 3.0; mlum = np.median(lum)
        # (dark cloth: its chromaticity is noise, its lightness says it)
        tol = 0.035 + 0.6 / max(mlum, 4.0)
        alike = (np.abs(chroma - med).max(1) < tol) & (lum > 0.35 * mlum - 6) & (lum < 2.6 * mlum + 12)
        if alike.mean() < same:
            continue
        out.append({"px": int(c), "x": int(xs.mean()), "y": int(ys.mean()), "box": [int(xs.min()), int(ys.min()), int(xs.max()), int(ys.max())], "same": round(float(alike.mean()), 2), "sliver": bool(sliver)})
    return out


p = argparse.ArgumentParser()
p.add_argument("out"); p.add_argument("globs", nargs="+")
p.add_argument("--min", type=int, default=6); p.add_argument("--most", type=int, default=2500); p.add_argument("--ring", type=int, default=4)
p.add_argument("--same", type=float, default=0.85); p.add_argument("--boxes", default=""); p.add_argument("--quiet", action="store_true")
p.add_argument("--slivers", action="store_true", help="count slits no wider than two pixels too")
p.add_argument("--near", type=int, default=8, help="bare skin (a key patch over --most) within this many pixels: the patch is its edge")
p.add_argument("--edge", type=int, default=1, help="pixels round a patch left out as the two surfaces' blend (1 for the game's own PNG frames; 4 for a page's JPEG frames)")
a = p.parse_args()
res, bad = {}, 0
for f in sorted(x for g in a.globs for x in glob.glob(g)):
    hits = check(f, a.min, a.most, a.ring, a.same, a.near, a.edge)
    res[Path(f).name] = hits
    hits = [x for x in hits if not x["sliver"] or a.slivers]
    if hits:
        bad += 1
        if a.boxes:
            Path(a.boxes).mkdir(parents=True, exist_ok=True)
            im = Image.open(f).convert("RGB")
            cuts = []
            for hh in hits[:6]:
                x0, y0, x1, y1 = hh["box"]
                cx, cy = (x0 + x1) // 2, (y0 + y1) // 2
                cuts.append(im.crop((cx - 40, cy - 40, cx + 40, cy + 40)).resize((320, 320), Image.NEAREST))
            d = ImageDraw.Draw(im)
            for hh in hits:
                x0, y0, x1, y1 = hh["box"]; d.rectangle((x0 - 8, y0 - 8, x1 + 8, y1 + 8), outline=(255, 255, 0), width=2)
            scale = 960 / im.width
            small = im.resize((960, int(im.height * scale)), Image.LANCZOS)
            sheet = Image.new("RGB", (960 + 320 * ((len(cuts) + 1) // 2), max(small.height, 640)), "black")
            sheet.paste(small, (0, 0))
            for k, c in enumerate(cuts):
                sheet.paste(c, (960 + 320 * (k // 2), 320 * (k % 2)))
            sheet.save(Path(a.boxes) / (Path(f).stem + ".jpg"), quality=88)
Path(a.out).write_text(json.dumps(res, indent=0), encoding="utf-8")
groups = {}
for n, hh in res.items():
    real = [x for x in hh if not x["sliver"]]
    k = n.rsplit("_", 1)[0]; q = groups.setdefault(k, [0, 0, 0, 0, 0]); q[0] += 1; q[1] += bool(real); q[2] += len(real); q[3] += sum(x["px"] for x in real); q[4] += len(hh) - len(real)
for k, q in sorted(groups.items()):
    if not a.quiet or q[1]:
        print(f"{k}: frames {q[0]} with patches {q[1]} patches {q[2]} px {q[3]} slivers {q[4]}")
print(f"{len(res)} frames, {bad} with a patch of skin inside a garment, {sum(len([x for x in v if not x['sliver']]) for v in res.values())} patches, "
      f"{sum(len([x for x in v if x['sliver']]) for v in res.values())} slivers (not counted)")
sys.exit(1 if bad else 0)
