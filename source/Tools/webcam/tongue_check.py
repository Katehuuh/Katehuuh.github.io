"""The tongue and jaw controls the webcam sent, from a run's trace (Web/mwh-webcam.mjs with ?mwhcam_trace=1), against what the video shows.

The fake camera loops the video, so a solved frame's video time is its camera time modulo the loop's length, from an offset the page does not
know: given --tongue START END (seconds of the video where the tongue is out), every offset in steps of 1/30 s is tried and the one where the
tongue control best separates the frames inside from those outside is kept (a clip with no tongue: leave --tongue out).

  python -I Tools/webcam/tongue_check.py <console.log> --loop 6.27 [--tongue 1.6 5.0] [--names Content/MwhWebcam/webcam_tables.json] [--skip 45]
Prints, for frames inside and outside the tongue window: the tongue-out control's median, 95th percentile and max, the share of frames over
0.3, and the jaw's median; then a strip of the control over two loops.
"""
import argparse
import json
import statistics


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("log")
    ap.add_argument("--loop", type=float, required=True)
    ap.add_argument("--tongue", type=float, nargs=2)
    ap.add_argument("--names", default="Content/MwhWebcam/webcam_tables.json")
    ap.add_argument("--skip", type=int, default=45, help="solved frames left out at the start (the neutral face)")
    ap.add_argument("--control", default="CTRL_expressions_tongueOut")
    a = ap.parse_args()
    names = json.load(open(a.names))["raw_names"]
    ti, ji = names.index(a.control), names.index("CTRL_expressions_jawOpen")
    fr = []
    for line in open(a.log, encoding="utf-8", errors="replace"):
        at = line.find("WEBCAM F {")
        if at >= 0:
            fr.append(json.loads(line[at + 9:]))
    fr = fr[a.skip:]
    if not fr:
        print("no traced frames")
        return
    t0 = fr[0]["cap"]
    rows = [((f["cap"] - t0) / 1000.0, f["c"][ti], f["c"][ji]) for f in fr]

    def split(offset):
        inside, outside = [], []
        for t, v, j in rows:
            vt = (t + offset) % a.loop
            (inside if a.tongue and a.tongue[0] <= vt <= a.tongue[1] else outside).append((v, j))
        return inside, outside

    best = 0.0
    if a.tongue:
        score = -1e9
        for k in range(int(a.loop * 30)):
            i, o = split(k / 30.0)
            if i and o:
                s = statistics.fmean(v for v, _ in i) - statistics.fmean(v for v, _ in o)
                if s > score:
                    score, best = s, k / 30.0
    inside, outside = split(best)

    def stats(name, part):
        if not part:
            return
        v = sorted(x for x, _ in part)
        j = sorted(y for _, y in part)
        print(f"  {name:8s} frames {len(v):4d}  tongue med {v[len(v) // 2]:.3f} p95 {v[int(0.95 * (len(v) - 1))]:.3f} max {v[-1]:.3f}"
              f"  over 0.3: {100.0 * sum(1 for x in v if x > 0.3) / len(v):5.1f} %  jaw med {j[len(j) // 2]:.3f}")

    print(f"{a.control}: {len(rows)} frames, offset {best:.2f} s")
    stats("tongue", inside)
    stats("no", outside)
    strip = "".join(" .:-=+*#%@"[min(9, int(v * 10))] for _, v, _ in rows[: int(2 * a.loop * 30)])
    print("  strip:", strip)


if __name__ == "__main__":
    main()
