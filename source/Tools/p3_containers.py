"""P3: the face texture containers' layout, from `-run=IoStore -list=<utoc> -csv=<csv>` listings.

  python -I p3_containers.py <csv> [<csv> ...] [--json <out>]

For every face texture index (packages under /HF_NNN/): its packages' span on disk against the sum of their sizes (the
index is contiguous when the span has no gap larger than one 64 KiB compression block), and the packed size per
texture role (Albedo, Normal, Cavity, the set asset).
"""
import argparse
import collections
import csv
import json
import re
import sys


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("csvs", nargs="+")
    ap.add_argument("--json", default="")
    a = ap.parse_args()
    per_index = collections.defaultdict(list)
    for path in a.csvs:
        with open(path, newline="") as f:
            rows = list(csv.reader(f, skipinitialspace=True))
        col = {k.strip(): i for i, k in enumerate(rows[0])}
        for r in rows[1:]:
            m = re.search(r"/HF_(\d+)/(\w+)$", r[col["PackageName"]])
            if not m:
                continue
            role = re.sub(r"^T_HF_\d+_", "", m.group(2)) if m.group(2).startswith("T_HF_") else "set"
            per_index[int(m.group(1))].append({"container": r[col["ContainerName"]], "offset": int(r[col["OffsetOnDisk"]]),
                                               "packed": int(r[col["CompressedSize"]]), "role": role})
    report = {"indices": len(per_index), "not_contiguous": [], "split_over_containers": [], "packed_mb": {}, "roles_mb": {}}
    roles = collections.defaultdict(list)
    sizes = []
    for index, parts in sorted(per_index.items()):
        if len({p["container"] for p in parts}) > 1:
            report["split_over_containers"].append(index)
            continue
        parts.sort(key=lambda p: p["offset"])
        span = parts[-1]["offset"] + parts[-1]["packed"] - parts[0]["offset"]
        total = sum(p["packed"] for p in parts)
        if span - total > 64 * 1024:
            report["not_contiguous"].append(index)
        sizes.append(total)
        for p in parts:
            roles[p["role"]].append(p["packed"])
    mb = lambda v: round(v / 2**20, 2)
    if sizes:
        report["packed_mb"] = {"min": mb(min(sizes)), "mean": mb(sum(sizes) / len(sizes)), "max": mb(max(sizes))}
    report["roles_mb"] = {k: mb(sum(v) / len(v)) for k, v in sorted(roles.items())}
    text = json.dumps(report, indent=1)
    if a.json:
        with open(a.json, "w", encoding="utf-8") as f:
            f.write(text)
    print(text)
    return 0 if report["indices"] and not report["not_contiguous"] and not report["split_over_containers"] else 1


if __name__ == "__main__":
    sys.exit(main())
