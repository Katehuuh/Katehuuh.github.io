"""S0: a cold visit's timeline from a run_page run (Tools/run_web.ps1 -Visitor -Net ...): when the page started, the module
compiled, the engine was ready, the face model ready (MWH_READY), the first complete view (MWH_VIEW_READY: the first useful,
interactive view), the preset picked then put together (MWH_HOLD start .. MWH_PRESET_READY), with the bytes the server had sent by
each mark and the link's use per 10 s.

  python -I s0_cold_report.py --run <run folder (console.log, serve.jsonl)> [--label <text>] [--json <out>] [--md <out>]
"""
import argparse
import json
import re
import sys
from pathlib import Path

MARKS = [
    ("page", r"UE_RUN BOOT page"),
    ("module compiled", r"UE_RUN BOOT wasm_compiled"),
    ("tier", r"WebGPU tier: (\w+)"),
    ("engine ready (cover lifts)", r"UE_RUN READY"),
    ("face model ready", r"UE_RUN MWH_READY"),
    ("first complete view", r"UE_RUN MWH_VIEW_READY"),
    ("preset picked", r"UE_RUN MWH_HOLD start"),
    ("preset complete", r"UE_RUN MWH_PRESET_READY"),
]


def main(argv=None) -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--run", required=True)
    ap.add_argument("--label", default="")
    ap.add_argument("--json", default=None)
    ap.add_argument("--md", default=None)
    args = ap.parse_args(argv)
    run = Path(args.run)
    lines = (run / "console.log").read_text(encoding="utf-8", errors="replace").splitlines()
    found = {}
    extra = {}
    for line in lines:
        m = re.match(r"\[\s*([\d.]+)\]", line)
        if not m:
            continue
        t = float(m.group(1))
        for name, pat in MARKS:
            if name not in found:
                mm = re.search(pat, line)
                if mm:
                    found[name] = t
                    if mm.groups():
                        extra[name] = mm.group(1)
        mm = re.search(r"SW OD STARTUP (\d+) blocks .* \((\d+) bytes to fetch", line)
        if mm and "startup" not in extra:
            extra["startup"] = f"{int(mm.group(1))} blocks, {int(mm.group(2)) / 1048576:.0f} MiB to fetch"
        mm = re.search(r"MWH_PRESET_READY (.*)$", line)
        if mm:
            extra["preset"] = mm.group(1).strip()
    # bytes the server sent by each mark (the server's clock; its first answer is the page's first request)
    rows = []
    log = run / "serve.jsonl"
    if log.is_file():
        rows = [json.loads(x) for x in log.read_text(encoding="utf-8").splitlines() if x.strip()]
    t0 = min((r["t0"] for r in rows), default=0.0)
    page_at = found.get("page", 0.0)

    def bytes_by(t_console):
        if not rows:
            return None
        # (console times count from the navigation; the page's first request is about BOOT page's time)
        limit = t0 + (t_console - page_at)
        return sum(r.get("bytes") or 0 for r in rows if r["t1"] <= limit)
    out = {"label": args.label, "marks": {}, "extra": extra}
    for name, _ in MARKS:
        if name in found:
            out["marks"][name] = {"s": round(found[name] - page_at, 1), "mib": None if bytes_by(found[name]) is None else round(bytes_by(found[name]) / 1048576, 1)}
    if "preset picked" in found and "preset complete" in found:
        out["preset_wait_s"] = round(found["preset complete"] - found["preset picked"], 1)
    use = []
    if rows:
        end = max(r["t1"] for r in rows)
        k = 0
        while t0 + k * 10 < end:
            b = sum(r.get("bytes") or 0 for r in rows if t0 + k * 10 <= r["t1"] < t0 + (k + 1) * 10)
            use.append(round(b * 8 / 10 / 1e6, 1))
            k += 1
        out["total_mib"] = round(sum(r.get("bytes") or 0 for r in rows) / 1048576, 1)
    out["mbit_per_10s"] = use
    md = [f"### {args.label or run.name}", "", "| Mark | s after the page started | MiB served by then |", "|---|---:|---:|"]
    for name, _ in MARKS:
        if name in out["marks"]:
            v = out["marks"][name]
            md.append(f"| {name}{' (' + extra[name] + ')' if name in extra else ''} | {v['s']} | {'' if v['mib'] is None else v['mib']} |")
    if "preset_wait_s" in out:
        md.append(f"| (the preset's own wait: pick to complete) | {out['preset_wait_s']} | |")
    md.append("")
    if extra.get("startup"):
        md.append(f"Start-up set: {extra['startup']}.")
    if use:
        md.append("Link use, Mbit/s per 10 s: " + ", ".join(str(x) for x in use[:24]) + (" ..." if len(use) > 24 else ""))
    text = "\n".join(md) + "\n"
    print(text)
    if args.md:
        Path(args.md).write_text(text, encoding="utf-8")
    if args.json:
        Path(args.json).write_text(json.dumps(out, indent=1), encoding="utf-8")
    return 0


if __name__ == "__main__":
    sys.exit(main())
