"""Full body's accuracy against the clip it watched (Docs/MOCAP_ROUND.md): the ground truth is the game playing a body clip
(Tools/webcam/render_clip.py: its MWH_BONES lines while the canvas was recorded), the test is the same build's Full body driven by that
recording as Chrome's fake camera (Tools/webcam/run_mocap.ps1 -NoMirror: the character moves as the person seen face to face, so its left
is the recorded character's left). Both log each limb's direction in component space every frame.

The fake camera loops the recording, so the test's time is matched to the recording's by the one offset (the tracker's delay included)
that makes the limbs agree best; then per limb: the mean and median angle between the two directions, and the elbows' and knees' bend
(the angle between the two bones, which no turn of the whole body changes) against the clip's.

Usage: python -I Tools/webcam/mocap_accuracy.py <render>/bones.txt <run>/console.log [--out <file.json>]
"""
import argparse
import json
import re
import sys

import numpy as np

LIMBS = ["upperarm_l", "lowerarm_l", "upperarm_r", "lowerarm_r", "thigh_l", "calf_l", "thigh_r", "calf_r", "pelvis", "hand_l", "hand_r"]
BENDS = {"elbow_l": ("upperarm_l", "lowerarm_l"), "elbow_r": ("upperarm_r", "lowerarm_r"), "knee_l": ("thigh_l", "calf_l"), "knee_r": ("thigh_r", "calf_r")}


def parse(lines, need_mocap):
    t, d = [], []
    for line in lines:
        m = re.search(r"MWH_BONES t=([\d.]+) anim=[\d.-]+ mocap=(\d)", line)
        if not m or (need_mocap and m.group(2) != "1"):
            continue
        dirs = []
        for name in LIMBS:
            v = re.search(r" %s=([-\d.]+),([-\d.]+),([-\d.]+)" % name, line)
            dirs.append([float(v.group(i)) for i in (1, 2, 3)] if v else [np.nan] * 3)
        t.append(float(m.group(1)))
        d.append(dirs)
    return np.array(t), np.array(d)


def angles(a, b):
    return np.degrees(np.arccos(np.clip(np.sum(a * b, axis=-1), -1.0, 1.0)))


def bend(d, pair):
    i, j = LIMBS.index(pair[0]), LIMBS.index(pair[1])
    return angles(d[:, i], d[:, j])


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("truth")
    ap.add_argument("run")
    ap.add_argument("--out")
    args = ap.parse_args()
    truth = open(args.truth, encoding="utf-8", errors="replace").read().splitlines()
    a = next(i for i, x in enumerate(truth) if "MWH_REC_START" in x)
    b = next(i for i, x in enumerate(truth) if "MWH_REC_END" in x)
    gt, gd = parse(truth[a:b], False)
    mt, md = parse(open(args.run, encoding="utf-8", errors="replace").read().splitlines(), True)
    if len(gt) < 10 or len(mt) < 10:
        sys.exit(f"too few lines: truth {len(gt)}, run {len(mt)}")
    gt -= gt[0]
    period = gt[-1]
    mt -= mt[0]
    # (the truth at any time: the nearest frame; the fake camera loops the recording)
    def truth_at(times):
        k = np.searchsorted(gt, np.mod(times, period))
        return gd[np.clip(k, 0, len(gt) - 1)]
    best = None
    for off in np.arange(0.0, period, 1.0 / 60.0):
        err = np.nanmean(angles(md[:, :8], truth_at(mt + off)[:, :8]))
        if best is None or err < best[0]:
            best = (err, off)
    off = best[1]
    gm = truth_at(mt + off)
    out = {"truth_frames": int(len(gt)), "run_frames": int(len(mt)), "recording_s": round(float(period), 2), "offset_s": round(float(off), 3),
           "limbs_deg": {}, "bends_deg": {}}
    for i, name in enumerate(LIMBS):
        e = angles(md[:, i], gm[:, i])
        out["limbs_deg"][name] = {"mean": round(float(np.nanmean(e)), 1), "median": round(float(np.nanmedian(e)), 1), "p90": round(float(np.nanpercentile(e, 90)), 1)}
    for name, pair in BENDS.items():
        e = np.abs(bend(md, pair) - bend(gm, pair))
        out["bends_deg"][name] = {"mean": round(float(np.nanmean(e)), 1), "median": round(float(np.nanmedian(e)), 1),
                                  "range_truth": round(float(np.nanmax(bend(gm, pair)) - np.nanmin(bend(gm, pair))), 1)}
    out["all_limbs_mean_deg"] = round(float(np.nanmean([v["mean"] for k, v in out["limbs_deg"].items() if k not in ("hand_l", "hand_r")])), 1)
    text = json.dumps(out, indent=1)
    print(text)
    if args.out:
        open(args.out, "w", encoding="utf-8").write(text)


if __name__ == "__main__":
    main()
