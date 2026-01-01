"""Sums up a Full body run (Tools/webcam/run_mocap.ps1, Docs/MOCAP_ROUND.md) from its console.log:
  - the game's frame rate before, with the webcam on and after (UE_RUN MWH_PERF lines: fps, the longest frame, the resolution);
  - the body tracker (the module's WEBCAM B lines, one per sample written): samples per second over the live window, the lowest over any one
    second, the time from a camera frame's arrival to its sample in memory, the pose tracker's time;
  - the hand tracker (WEBCAM H lines): its time, how often each hand was found;
  - the game's solve (UE_RUN MWH_MOCAP lines): its time, the feet held, the jump's height read from the picture;
  - the face solver beside it (WEBCAM F lines: its rate).
Usage: python -I Tools/webcam/mocap_summary.py <console.log> [--json <out>]
"""
import json
import re
import sys

import numpy as np


def pct(a, p):
    return round(float(np.percentile(a, p)), 1) if len(a) else None


def main():
    path = sys.argv[1]
    lines = open(path, encoding="utf-8", errors="replace").read().splitlines()
    out = {}
    for line in lines:
        m = re.search(r"UE_RUN MWH_PERF tag=(\w+) frames=\d+ fps=([\d.]+) frame_ms=[\d.]+ frame_p95_ms=([\d.]+) frame_max_ms=([\d.]+).*gpu_ms=([\d.]+).*resolution_pct=([\d.]+) canvas=(\S+)", line)
        if m:
            out["perf_" + m.group(1)] = {"fps": float(m.group(2)), "p95_ms": float(m.group(3)), "max_ms": float(m.group(4)), "gpu_ms": float(m.group(5)),
                                         "resolution_pct": float(m.group(6)), "canvas": m.group(7)}
    body = [json.loads(re.search(r"WEBCAM B (\{.*\})", x).group(1)) for x in lines if "WEBCAM B {" in x]
    hands = [json.loads(re.search(r"WEBCAM H (\{.*\})", x).group(1)) for x in lines if "WEBCAM H {" in x]
    face = [json.loads(re.search(r"WEBCAM F (\{.*\})", x).group(1)) for x in lines if "WEBCAM F {" in x]
    if body:
        t = np.array([b["t"] for b in body])
        # (the live window: from the second second of samples, so the trackers' first frames are out)
        keep = t >= t[0] + 2000
        tk = t[keep]
        found = np.array([b["found"] for b in body])[keep]
        secs = (tk[-1] - tk[0]) / 1000
        per_s = [int(np.sum((tk >= s) & (tk < s + 1000))) for s in np.arange(tk[0], tk[-1] - 1000, 250)]
        gaps = np.diff(tk)
        out["body"] = {"samples": int(len(tk)), "seconds": round(float(secs), 1), "fps_avg": round(float((len(tk) - 1) / secs), 1),
                       "fps_min_1s": min(per_s) if per_s else None, "found_share": round(float(found.mean()), 3),
                       "gap_ms": {"median": pct(gaps, 50), "p95": pct(gaps, 95), "max": round(float(gaps.max()), 1)},
                       "frame_to_memory_ms": {"median": pct([b["lat"] for b in body], 50), "p95": pct([b["lat"] for b in body], 95)},
                       "pose_ms": {"median": pct([b["pose"] for b in body], 50), "p95": pct([b["pose"] for b in body], 95)}}
    if hands:
        ok = np.array([h["ok"] for h in hands])
        th = np.array([h["t"] for h in hands])
        out["hands"] = {"results": int(len(hands)), "per_s": round(float((len(th) - 1) / ((th[-1] - th[0]) / 1000)), 1) if len(th) > 1 else 0,
                        "ms": {"median": pct([h["ms"] for h in hands], 50), "p95": pct([h["ms"] for h in hands], 95)},
                        "found_share_left_right": [round(float(ok[:, 0].mean()), 3), round(float(ok[:, 1].mean()), 3)]}
    mocap = [x for x in lines if "UE_RUN MWH_MOCAP n=" in x]
    if mocap:
        get = lambda k: np.array([float(re.search(r" %s=([-\d.]+)" % k, x).group(1)) for x in mocap])
        locked = get("locked").astype(int)
        out["solve"] = {"samples": len(mocap), "solve_ms": {"median": pct(get("solve_ms"), 50), "max": round(float(get("solve_ms").max()), 3)},
                        "air_cm": {"max": round(float(get("air").max()), 1), "share_over_3cm": round(float((get("air") > 3).mean()), 3)},
                        "feet_held_share_left_right": [round(float(((locked & 1) > 0).mean()), 3), round(float(((locked & 2) > 0).mean()), 3)],
                        "fingers_share_left_right": [round(float(((get("fingers").astype(int) & 1) > 0).mean()), 3), round(float(((get("fingers").astype(int) & 2) > 0).mean()), 3)],
                        "jumped": int(get("jumped").sum())}
    if face:
        tf = np.array([f["t"] for f in face])
        if len(tf) > 1:
            out["face"] = {"frames": len(face), "fps": round(float((len(tf) - 1) / ((tf[-1] - tf[0]) / 1000)), 1)}
    text = json.dumps(out, indent=1)
    print(text)
    if "--json" in sys.argv:
        open(sys.argv[sys.argv.index("--json") + 1], "w", encoding="utf-8").write(text)


if __name__ == "__main__":
    main()
