"""The byte spans of each content folder in a stage's IoStore containers, for the on-demand worker's prefetch groups.

  python -I item_ranges.py --stage <staged Wasm folder> --out <groups.json> <csv> [<csv> ...] [--merge-gap 256KiB]

Input: the engine's container listings (`UnrealEditor-Cmd <project> -run=IoStore -list=<utoc> -csv=<csv>`; Tools/p5_containers.ps1
writes them). Output: {"groups": {"<package name>": [[<container .ucas path in the stage>, offset, length], ...]}}, one group per
package (the worker matches a folder by prefix: every package in it and below, or with "=<folder>" the folder's own packages).
The spans are the packed bytes as the container stores them (its offsets on disk), a package's chunks in one container joined
when less than --merge-gap apart. `Tools/web_publish.py build --groups <groups.json>` puts them into the published list; the game
asks the worker to prefetch a groom's or an outfit size's packages before it loads them (Source/MetaWebHuman/MwhWebPrefetch.h).
"""
import argparse
import csv
import json
import re
import sys
from pathlib import Path


def parse_size(text: str) -> int:
    m = re.fullmatch(r"\s*(\d+)\s*([KM]i?B)?\s*", text, re.IGNORECASE)
    if not m:
        raise argparse.ArgumentTypeError(f"not a size: {text!r}")
    unit = (m.group(2) or "").upper()
    return int(m.group(1)) * (1 << 20 if unit.startswith("M") else 1 << 10 if unit.startswith("K") else 1)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("csvs", nargs="+")
    ap.add_argument("--stage", required=True, help="the staged Wasm folder the listings were made from (to find each container)")
    ap.add_argument("--out", required=True)
    ap.add_argument("--merge-gap", type=parse_size, default=256 << 10)
    a = ap.parse_args()
    stage = Path(a.stage)
    containers = {}
    for ucas in stage.rglob("*.ucas"):
        containers[ucas.stem] = ucas.relative_to(stage).as_posix()
    spans = {}   # folder -> container path -> [(offset, end)]
    rows_n = 0
    for path in a.csvs:
        with open(path, newline="", encoding="utf-8") as f:
            rows = list(csv.reader(f, skipinitialspace=True))
        if not rows:
            continue
        col = {k.strip(): i for i, k in enumerate(rows[0])}
        for r in rows[1:]:
            if len(r) < len(col):
                continue
            package = r[col["PackageName"]].strip()
            container = r[col["ContainerName"]].strip()
            size = int(r[col["CompressedSize"]])
            if not package.startswith("/") or "/" not in package[1:] or size <= 0:
                continue
            file = containers.get(container)
            if not file:
                print(f"item_ranges: no {container}.ucas in {stage}", file=sys.stderr)
                return 2
            offset = int(r[col["OffsetOnDisk"]])
            spans.setdefault(package, {}).setdefault(file, []).append((offset, offset + size))
            rows_n += 1
    groups = {}
    total = 0
    for folder in sorted(spans):
        out = []
        for file, items in sorted(spans[folder].items()):
            items.sort()
            cur = list(items[0])
            for s, e in items[1:]:
                if s - cur[1] <= a.merge_gap:
                    cur[1] = max(cur[1], e)
                else:
                    out.append([file, cur[0], cur[1] - cur[0]])
                    cur = [s, e]
            out.append([file, cur[0], cur[1] - cur[0]])
        groups[folder] = out
        total += sum(s[2] for s in out)
    Path(a.out).write_text(json.dumps({"groups": groups}, separators=(",", ":")), encoding="utf-8")
    print(f"item_ranges: {len(groups)} packages, {sum(len(v) for v in groups.values())} spans, {total / 2**20:.1f} MiB, from {rows_n} chunks -> {a.out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
