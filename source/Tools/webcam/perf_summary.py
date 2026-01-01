"""Summary of a webcam cost run (Tools/webcam/run_perf.ps1): the game's frames before, live and after (UE_RUN MWH_PERF), the solver's trace
(WEBCAM F lines) and the main thread's health (PERFMAIN lines, split into webcam on and off by whether solved frames fell in each window).

  python -I Tools/webcam/perf_summary.py <console.log> [--json out.json]
"""
import argparse
import json
import re
import statistics


def q(v, p):
    s = sorted(v)
    return s[min(len(s) - 1, int(p * len(s)))] if s else 0.0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("log")
    ap.add_argument("--json")
    ap.add_argument("--skip", type=int, default=30, help="solved frames left out at the start (shader warm-up, neutral face)")
    a = ap.parse_args()
    perf, frames, main_lines, status, other = {}, [], [], [], []
    for line in open(a.log, encoding="utf-8", errors="replace"):
        m = re.search(r"UE_RUN MWH_PERF tag=(\S+) (.*)", line)
        if m:
            perf[m.group(1)] = {k: float(v) if re.fullmatch(r"-?[\d.]+", v) else v for k, v in re.findall(r"(\w+)=(\S+)", m.group(2))}
            continue
        at = line.find("WEBCAM F {")
        if at >= 0:
            frames.append(json.loads(line[at + 9:]))
            continue
        at = line.find("PERFMAIN {")
        if at >= 0:
            main_lines.append(json.loads(line[at + 9:]))
            continue
        if "MWH_WEBCAM" in line:
            status.append(line.strip()[-220:])
        elif "WEBCAM" in line and ("READY" in line or "ERROR" in line or "WORKER" in line):
            other.append(line.strip()[-220:])
    out = {"game": perf}
    print("game frames (MWH_PERF):")
    for tag, p in perf.items():
        print(f"  {tag:8s} fps {p.get('fps', 0):6.2f}  frame med {p.get('frame_ms', 0):6.2f}  p95 {p.get('frame_p95_ms', 0):6.2f}  max {p.get('frame_max_ms', 0):7.1f} ms"
              f"  game {p.get('game_ms', 0):5.2f} wait {p.get('wait_ms', 0):5.2f} render {p.get('render_ms', 0):5.2f} gpu {p.get('gpu_ms', 0):5.2f}  res {p.get('resolution_pct', 0)} %  {p.get('canvas', '')}")
    body = frames[a.skip:] if len(frames) > a.skip else frames
    tr = {}
    if body:
        tr["frames"] = len(frames)
        for k in body[0]["ms"]:
            v = [f["ms"][k] for f in body]
            tr[k] = {"med": round(statistics.median(v), 2), "p95": round(q(v, 0.95), 2), "max": round(max(v), 2)}
        ts = [f["t"] for f in body]
        gaps = [b - a_ for a_, b in zip(ts, ts[1:])]
        tr["solver_fps"] = round(1000 * (len(ts) - 1) / (ts[-1] - ts[0]), 2) if len(ts) > 1 else 0
        tr["gap_med"] = round(statistics.median(gaps), 1) if gaps else 0
        tr["gap_p95"] = round(q(gaps, 0.95), 1) if gaps else 0
        tr["gap_max"] = round(max(gaps), 1) if gaps else 0
        tr["gaps_over_100"] = sum(1 for g in gaps if g > 100)
        lat = [f["t"] - f["cap"] for f in body]
        tr["latency"] = {"med": round(statistics.median(lat), 1), "p95": round(q(lat, 0.95), 1)}
        tr["detector_runs"] = sum(1 for f in frames if f["ms"].get("det", 0) > 0)
        print(f"solver trace: {len(frames)} frames, timing over {len(body)}")
        for k, v in tr.items():
            print(f"  {k}: {v}")
    out["trace"] = tr
    if main_lines:
        live_t = [f["t"] / 1000 for f in frames]
        on, off = [], []
        for m in main_lines:
            n = sum(1 for t in live_t if m["t"] - 5 <= t <= m["t"])
            (on if n > 10 else off).append(m)
        def agg(ms):
            if not ms:
                return {}
            tops = {}
            for m in ms:
                for e in m.get("top", []):
                    k, v = e.rsplit("=", 1)
                    tops[k] = tops.get(k, 0) + float(v)
            return {"windows": len(ms), "raf_med": statistics.median(m["med"] for m in ms), "raf_p95_med": statistics.median(m["p95"] for m in ms),
                    "raf_max": max(m["max"] for m in ms), "over50_per_min": round(60 * sum(m["over50"] for m in ms) / (5 * len(ms)), 1),
                    "loaf_per_min": round(60 * sum(m["loaf"] for m in ms) / (5 * len(ms)), 1), "block_ms_per_s": round(sum(m["blockMs"] for m in ms) / (5 * len(ms)), 1),
                    "top": sorted(((k, round(v)) for k, v in tops.items()), key=lambda x: -x[1])[:6]}
        out["main_on"], out["main_off"] = agg(on), agg(off)
        print("main thread, webcam off:", out["main_off"])
        print("main thread, webcam on: ", out["main_on"])
    for s in status[-6:] + other[-6:]:
        print("  |", s)
    if a.json:
        json.dump(out, open(a.json, "w"), indent=1)


if __name__ == "__main__":
    main()
