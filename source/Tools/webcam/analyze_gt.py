"""Compares what the webcam solved from a ground-truth video with the face clip that made the video (Docs/WEBCAM_ROUND.md).

The video is a front camera on a preset playing a known face clip, written as .y4m (frame k = clip time k / fps); Chrome's fake camera plays
it in a loop; the page logs the solved controls with their times (Web/mwh-webcam.mjs, trace). Which video time a solved frame belongs to is
found by sliding the loop until the solved jaw, blink, brow and mouth curves best match the clip's (the start of the camera is not known to the
page); the same slide gives the delay of the solver behind the picture.

  python -I Tools/webcam/analyze_gt.py <console.log> <clip.csv> --out <folder> [--fps 30] [--loop 1362] [--offset-from-lead 0]
      writes <folder>/compare.csv (per control: correlation, RMSE, peak of the clip, peak solved), <folder>/curves.png (the key curves, clip
      against solved) and prints the summary lines the round's document quotes
"""
import argparse
import csv
import json
import math
import sys
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFont

GROUPS = {
    "jaw": ["jawOpen"],
    "blink": ["eyeBlinkL", "eyeBlinkR"],
    "brows": ["browDownL", "browDownR", "browRaiseInL", "browRaiseInR", "browRaiseOuterL", "browRaiseOuterR", "browLateralL", "browLateralR"],
    "mouth corners": ["mouthCornerPullL", "mouthCornerPullR", "mouthStretchL", "mouthStretchR", "mouthCornerDepressL", "mouthCornerDepressR", "mouthDimpleL", "mouthDimpleR"],
    "lips": ["mouthFunnelDL", "mouthFunnelDR", "mouthLipsPurseDL", "mouthLipsPurseDR", "mouthLipsTogetherDL", "mouthLipsTogetherDR", "mouthUpperLipRaiseL", "mouthUpperLipRaiseR"],
    "eye direction": ["eyeLookUpL", "eyeLookUpR", "eyeLookLeftL", "eyeLookLeftR", "eyeLookRightL", "eyeLookRightR"],
}
KEY = ["jawOpen", "eyeBlinkL", "eyeBlinkR", "browDownL", "browRaiseInL", "browRaiseOuterR", "mouthCornerPullL", "mouthCornerPullR", "mouthFunnelDL"]


def load_trace(path):
    rows = []
    for line in open(path, encoding="utf-8", errors="replace"):
        at = line.find("WEBCAM F {")
        if at >= 0:
            rows.append(json.loads(line[at + 9:]))
    return rows


def load_clip(path):
    with open(path) as handle:
        r = csv.reader(handle)
        head = next(r)
        data = np.array([[float(x) for x in row] for row in r])
    return head[2:], data[:, 1], data[:, 2:]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("log")
    ap.add_argument("clip")
    ap.add_argument("--out", required=True)
    ap.add_argument("--names", default=None, help="webcam_tables.json (the solver's control names)")
    ap.add_argument("--fps", type=float, default=30.0)
    ap.add_argument("--loop", type=int, default=1362, help="frames of the video before it repeats")
    ap.add_argument("--lead", type=float, default=0.0, help="seconds of neutral face before the clip in the video")
    ap.add_argument("--scale-search", type=float, nargs=2, default=None, metavar=("MIN", "MAX"), help="also search the video's pace (a factor on the page clock), e.g. 0.94 1.06")
    ap.add_argument("--arrival", action="store_true", help="align on the page clock at the frame's arrival, not the camera's capture time")
    ap.add_argument("--skip", type=float, default=0.0, help="leave out the first seconds of the run (the neutral calibration)")
    a = ap.parse_args()
    out = Path(a.out)
    out.mkdir(parents=True, exist_ok=True)
    tr = load_trace(a.log)
    names = json.load(open(a.names))["raw_names"] if a.names else None
    if names is None:
        sys.exit("--names is needed")
    t = np.array([f["t"] for f in tr]) / 1000.0
    cap = np.array([f["t" if a.arrival else "cap"] for f in tr]) / 1000.0   # (--arrival: the frames' arrival times, when the camera's own timestamps do not run at the pace of the page)
    C = np.array([f["c"] for f in tr])
    cn, ct, CD = load_clip(a.clip)
    cidx = {n.lower(): i for i, n in enumerate(cn)}   # (the clip's names are stored lower case; FName compares without case)
    loop_s = a.loop / a.fps

    def clip_at(v, name):
        """the clip's control at video times v (seconds, the video's own time; the neutral lead-in first)"""
        c = CD[:, cidx[name.lower()]]
        return np.interp(v - a.lead, ct, c, left=c[0], right=c[-1])

    key_full = ["CTRL_expressions_" + k for k in KEY]
    # slide the loop: video time of a solved frame = (time - start) mod loop
    def score_at(start, scale):
        v = ((cap - start) / scale) % loop_s
        s = 0.0
        for n in key_full:
            x = C[:, names.index(n)]
            y = clip_at(v, n)
            if x.std() < 1e-6 or y.std() < 1e-6:
                continue
            s += np.corrcoef(x, y)[0, 1]
        return s

    # (a camera that cannot keep its pace under load plays the video a little slower than its frame rate: --scale-search finds the pace too)
    scales = np.arange(a.scale_search[0], a.scale_search[1] + 1e-9, 0.005) if a.scale_search else [1.0]
    best = (-9, 0.0, 1.0)
    for scale in scales:
        for start in np.arange(0.0, loop_s * scale, 0.05 if a.scale_search else 0.01):
            s = score_at(start, scale)
            if s > best[0]:
                best = (s, start, scale)
    if a.scale_search:
        for start in np.arange(best[1] - 0.06, best[1] + 0.06, 0.01):
            s = score_at(start, best[2])
            if s > best[0]:
                best = (s, start, best[2])
    start, scale = best[1], best[2]
    # refine the delay: the solver's output is later than its picture by this much (the picture's own time is cap)
    v = ((cap - start) / scale) % loop_s
    delays = {}
    for n in key_full:
        x = C[:, names.index(n)]
        errs = []
        for d in np.arange(-0.10, 0.20, 0.005):
            y = clip_at(((cap - start - d) / scale) % loop_s, n)
            errs.append((np.sqrt(np.mean((x - y) ** 2)), d))
        delays[n] = min(errs)[1]
    delay = float(np.median(list(delays.values())))
    v = ((cap - start - delay) / scale) % loop_s
    # the part of the run that is the clip (not the lead-in) and after the skip
    inclip = (v >= a.lead) & (v <= a.lead + ct[-1]) & ((t - t[0]) >= a.skip)
    print(f"alignment: camera start at {start:.2f} s of the page clock, video pace x{scale:.3f}, solver behind the picture by {delay * 1000:.0f} ms, match score {best[0]:.2f} (of {len(key_full)})")
    print(f"frames compared {int(inclip.sum())} of {len(t)} ({(v[inclip].max() - v[inclip].min()):.1f} s of the clip)")
    rows = []
    for k, n in enumerate(names):
        if n.lower() not in cidx:
            continue
        x = C[inclip, k]
        y = clip_at(v[inclip], n)
        if y.max() < 0.05 and x.max() < 0.05:
            continue
        r = float(np.corrcoef(x, y)[0, 1]) if x.std() > 1e-6 and y.std() > 1e-6 else float("nan")
        rows.append((n.replace("CTRL_expressions_", ""), r, float(np.sqrt(np.mean((x - y) ** 2))), float(y.max()), float(x.max()), float(np.mean(x - y))))
    with open(out / "compare.csv", "w", newline="") as handle:
        w = csv.writer(handle)
        w.writerow(["control", "correlation", "rmse", "clip_peak", "solved_peak", "mean_error"])
        for r in sorted(rows, key=lambda r: -r[3]):
            w.writerow([r[0]] + [f"{x:.4f}" for x in r[1:]])
    rd = {r[0]: r for r in rows}
    print("group             controls  mean r   median r  mean rmse")
    for g, members in GROUPS.items():
        sel = [rd[m] for m in members if m in rd and not math.isnan(rd[m][1])]
        if sel:
            print(f"  {g:16s} {len(sel):3d}      {np.mean([s[1] for s in sel]):.3f}    {np.median([s[1] for s in sel]):.3f}     {np.mean([s[2] for s in sel]):.3f}")
    print("key controls: correlation r, rmse, clip peak, solved peak")
    for k in KEY:
        if k in rd:
            r = rd[k]
            print(f"  {k:20s} r {r[1]:.3f}  rmse {r[2]:.3f}  clip {r[3]:.2f}  solved {r[4]:.2f}")
    allr = [r[1] for r in rows if r[3] >= 0.3 and not math.isnan(r[1])]
    print(f"all controls the clip drives to 0.3 or more: {len(allr)}, median r {np.median(allr):.3f}, share with r >= 0.7: {np.mean(np.array(allr) >= 0.7):.2f}")

    # the key curves, clip against solved, over one pass of the clip (sorted by video time)
    order = np.argsort(v[inclip])
    vv = v[inclip][order] - a.lead
    W, H, rowsN = 1600, 150 * len(KEY) + 30, len(KEY)
    img = Image.new("RGB", (W, H), (24, 24, 24))
    d = ImageDraw.Draw(img)
    font = ImageFont.load_default()
    x0, x1 = 120, W - 20
    tmax = float(ct[-1])
    for i, k in enumerate(KEY):
        n = "CTRL_expressions_" + k
        y0 = 20 + i * 150
        d.rectangle([x0, y0, x1, y0 + 120], outline=(70, 70, 70))
        d.text((8, y0 + 50), k, fill=(220, 220, 220), font=font)
        yy = np.interp(np.linspace(0, tmax, 900), ct, CD[:, cidx[n.lower()]])
        pts = [(x0 + (x1 - x0) * j / 899, y0 + 120 - 115 * yy[j]) for j in range(900)]
        d.line(pts, fill=(90, 190, 255), width=2)
        xs = C[inclip, names.index(n)][order]
        pts = [(x0 + (x1 - x0) * float(vv[j]) / tmax, y0 + 120 - 115 * float(xs[j])) for j in range(len(vv))]
        d.line(pts, fill=(255, 150, 60), width=1)
    d.text((x0, 4), "blue: the clip's own curve   orange: solved from the video (page, WebGPU)", fill=(230, 230, 230), font=font)
    img.save(out / "curves.png")
    json.dump({"start": start, "scale": scale, "delay_ms": delay * 1000, "score": best[0]}, open(out / "alignment.json", "w"))


if __name__ == "__main__":
    main()

