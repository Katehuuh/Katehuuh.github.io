"""P5: the wardrobe containers' layout (pakchunk20..24), from `-run=IoStore -list=<utoc> -csv=<csv>` listings.

  python -I p5_containers.py <csv> [<csv> ...] [--json <out>]

Per groom (its folder: .../GroomAssets/<Slot>/<Groom>/: binding, groom, cards, helmet meshes, textures), per outfit size
(.../Wardrobe/Outfits/<Outfit>/<Size>/: the fit data and the mesh) and per outfit's shared materials and textures: the packed
bytes a visitor fetches when it is first worn (the on-demand worker reads its blocks: its packed size plus at most one 1 MiB
block at each end of a range), and whether its packages are one contiguous range of its container per chunk type (IoStore
writes every package's export data first and all bulk data after it, so an item is at best two ranges: its exports and its bulk
data; contiguous: no gap larger than one 64 KiB compression block). Also the containers' totals.
"""
import argparse
import collections
import csv
import json
import re
import sys


def item_of(package):
    m = re.search(r"/Grooms/GroomAssets/(\w+)/(\w+)/", package)
    if m:
        return ("groom", m.group(2), m.group(1))
    m = re.search(r"/Wardrobe/Outfits/(\w+)/(\w+)/", package)
    if m:
        return ("outfit size", f"{m.group(1)}/{m.group(2)}", m.group(1))
    m = re.search(r"/Wardrobe/Outfits/(\w+)/[^/]+$", package)
    if m:
        return ("outfit asset", m.group(1), m.group(1))
    if "/Optional/Clothing/" in package:
        return ("outfit materials", "Core Data clothing (materials, textures)", "DefaultGarment")
    if "/Wardrobe/Samples/" in package:
        return ("outfit materials", "sample clothing (materials, textures)", "samples")
    m = re.search(r"/Grooms/(Thumbnails|HighlightsTextures)/", package)
    if m:
        return ("shared", m.group(1), "")
    if "/Wardrobe/SourceHeads/" in package:
        return ("shared", "SourceHeads", "")
    return ("other", package.rsplit("/", 1)[0], "")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("csvs", nargs="+")
    ap.add_argument("--json", default="")
    a = ap.parse_args()
    items = collections.defaultdict(list)
    containers = collections.Counter()
    for path in a.csvs:
        with open(path, newline="") as f:
            rows = list(csv.reader(f, skipinitialspace=True))
        col = {k.strip(): i for i, k in enumerate(rows[0])}
        for r in rows[1:]:
            package = r[col["PackageName"]]
            packed = int(r[col["CompressedSize"]])
            container = r[col["ContainerName"]]
            containers[container] += packed
            kind, name, group = item_of(package)
            items[(kind, name, group)].append({"container": container, "offset": int(r[col["OffsetOnDisk"]]), "packed": packed,
                                               "type": r[col["ChunkType"]]})
    mb = lambda v: round(v / 2**20, 2)
    out = {"containers_mb": {k: mb(v) for k, v in sorted(containers.items())}, "items": [], "not_contiguous": [], "split": []}
    for (kind, name, group), parts in sorted(items.items()):
        total = sum(p["packed"] for p in parts)
        conts = sorted({p["container"] for p in parts})
        entry = {"kind": kind, "name": name, "group": group, "packed_mb": mb(total), "chunks": len(parts), "containers": conts}
        if len(conts) == 1:
            # per chunk type, the number of ranges (gaps over one compression block start a new range)
            ranges = 0
            for ctype in sorted({p["type"] for p in parts}):
                same = sorted((p for p in parts if p["type"] == ctype), key=lambda p: p["offset"])
                ranges += 1
                for prev, cur in zip(same, same[1:]):
                    if cur["offset"] - (prev["offset"] + prev["packed"]) > 64 * 1024:
                        ranges += 1
            entry["ranges"] = ranges
            entry["contiguous"] = ranges <= len({p["type"] for p in parts})
            if not entry["contiguous"] and kind in ("groom", "outfit size"):
                out["not_contiguous"].append(name)
        elif kind in ("groom", "outfit size"):
            out["split"].append(name)
        out["items"].append(entry)
    for kind in ("groom", "outfit size"):
        sizes = sorted(e["packed_mb"] for e in out["items"] if e["kind"] == kind)
        if sizes:
            out[f"{kind}_mb"] = {"count": len(sizes), "min": sizes[0], "median": sizes[len(sizes) // 2], "max": sizes[-1],
                                 "sum": round(sum(sizes), 1)}
    groups = collections.defaultdict(list)
    for e in out["items"]:
        if e["kind"] == "groom":
            groups[e["group"]].append(e["packed_mb"])
    out["groom_mb_by_slot"] = {g: {"count": len(v), "min": min(v), "median": sorted(v)[len(v) // 2], "max": max(v)} for g, v in sorted(groups.items())}
    text = json.dumps(out, indent=1)
    if a.json:
        with open(a.json, "w", encoding="utf-8") as f:
            f.write(text)
    print(json.dumps({k: v for k, v in out.items() if k != "items"}, indent=1))
    return 0 if not out["not_contiguous"] and not out["split"] else 1


if __name__ == "__main__":
    sys.exit(main())
