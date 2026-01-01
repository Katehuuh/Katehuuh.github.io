"""c4track: one run's tracking numbers (Tools/webcam/run_mocap.ps1 console.log): the parts followed (UE_RUN MWH_MOCAP parts=), the feet held,
the limbs' steadiness from the per-frame directions (UE_RUN MWH_BONES while the webcam drives: the median second difference, deg per frame,
the largest single-frame turn and the frames that turn over 15 degrees: a flip or a spin), the perf windows (MWH_PERF), the stop's fade.
Usage: track_summary.py <console.log> [more logs...]"""
import re, sys, json, numpy as np
LIMBS = ["upperarm_l", "lowerarm_l", "upperarm_r", "lowerarm_r", "thigh_l", "calf_l", "thigh_r", "calf_r", "pelvis", "hand_l", "hand_r"]
PARTS = ["head", "shoulders", "hips", "arm_l", "arm_r", "leg_l", "leg_r"]
def summary(path):
    lines = open(path, encoding="utf-8", errors="replace").read().splitlines()
    out = {"run": path.split("\\")[-2]}
    parts, locked, limbs = [], [], []
    for l in lines:
        m = re.search(r"MWH_MOCAP n=\d+ .*?locked=(\d+) limbs=(\d+)(?: fingers=\d+ parts=(\d+))?", l)
        if m:
            locked.append(int(m.group(1))); limbs.append(int(m.group(2))); parts.append(int(m.group(3)) if m.group(3) else -1)
    if parts:
        out["samples"] = len(parts)
        if parts[0] >= 0:
            P = np.array(parts)
            out["parts_on_pct"] = {n: round(100 * float(np.mean((P >> i) & 1)), 1) for i, n in enumerate(PARTS)}
            out["parts_switches"] = {n: int(np.sum(np.abs(np.diff((P >> i) & 1)))) for i, n in enumerate(PARTS)}
        L = np.array(limbs); K = np.array(locked)
        out["limbs_on_pct"] = {n: round(100 * float(np.mean((L >> i) & 1)), 1) for i, n in enumerate(["arm_l", "arm_r", "leg_l", "leg_r"])}
        for side, bit in (("l", 1), ("r", 2)):
            legs = ((L >> (2 + bit - 1)) & 1) == 1
            out["foot_locked_pct_" + side] = round(100 * float(np.mean((K[legs] & bit) > 0)), 1) if legs.any() else None
    D = []
    for l in lines:
        m = re.search(r"MWH_BONES t=[\d.]+ anim=[\d.-]+ mocap=1", l)
        if not m: continue
        row = []
        for n in LIMBS:
            v = re.search(r" %s=([-\d.]+),([-\d.]+),([-\d.]+)" % n, l)
            row.append([float(v.group(i)) for i in (1, 2, 3)] if v else [np.nan] * 3)
        D.append(row)
    if len(D) > 10:
        D = np.array(D)
        D /= np.maximum(np.linalg.norm(D, axis=-1, keepdims=True), 1e-9)
        step = np.degrees(np.arccos(np.clip(np.sum(D[1:] * D[:-1], -1), -1, 1)))
        acc = np.degrees(np.linalg.norm(D[2:] - 2 * D[1:-1] + D[:-2], axis=-1))
        out["frames"] = len(D)
        out["jitter_deg"] = {n: round(float(np.nanmedian(acc[:, i])), 3) for i, n in enumerate(LIMBS)}
        out["jitter_all"] = round(float(np.nanmedian(acc[:, :9])), 3)
        out["max_step_deg"] = round(float(np.nanmax(step[:, :11])), 1)
        out["steps_over_15"] = int(np.sum(step[:, :11] > 15))
    for l in lines:
        m = re.search(r"MWH_PERF tag=(\w+) frames=\d+ fps=([\d.]+) frame_ms=[\d.]+ frame_p95_ms=([\d.]+) frame_max_ms=([\d.]+)", l)
        if m: out["perf_" + m.group(1)] = {"fps": float(m.group(2)), "p95_ms": float(m.group(3)), "max_ms": float(m.group(4))}
    t = {}
    for l in lines:
        for k in ("MWH_MOCAP_FADE", "MWH_MOCAP_END", "MWH_MOCAP_START"):
            m = re.match(r"^\[\s*([\d.]+)\].*" + k, l)
            if m: t.setdefault(k, float(m.group(1)))
    if "MWH_MOCAP_FADE" in t and "MWH_MOCAP_END" in t: out["fade_out_s"] = round(t["MWH_MOCAP_END"] - t["MWH_MOCAP_FADE"], 2)
    return out
for p in sys.argv[1:]:
    print(json.dumps(summary(p)))
