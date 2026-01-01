"""The patch gate's sum from the game's own counts (mwh.Debug.PatchCount 1: MwhPatchCount.cpp counts each recorded frame in memory by patch_gate.py's rules, no picture is written).

  python -I Tools/garments/patch_lines.py <game log, lines.txt or a page's lines.json> [...] [--frames N] [--slivers] [--quiet]

Per set, clip and view: the frames, those with a patch, the patches, their pixels, and the slits no wider than two pixels (told apart, not counted unless --slivers).
A frame without skin, without stage or without cloth proves nothing: it is an error, as is a number of frames other than --frames. Exit 1 on a patch, 2 on such an error."""
import argparse, json, re, sys

LINE = re.compile(r"MWH_PATCH frame=(\S+) clip_s=(\S+) patches=(\d+) slivers=(\d+) skin_px=(\d+) stage_px=(\d+) at=(\S+)")
p = argparse.ArgumentParser()
p.add_argument("logs", nargs="+"); p.add_argument("--frames", type=int, default=0)
p.add_argument("--slivers", action="store_true"); p.add_argument("--quiet", action="store_true")
a = p.parse_args()
frames, errors = {}, []
for path in a.logs:
    text = open(path, encoding="utf-8-sig", errors="replace").read()
    for line in json.loads(text) if path.endswith(".json") else text.splitlines():
        m = LINE.search(str(line))
        if m:
            frames[m[1]] = m
groups = {}
for name, m in frames.items():
    patches, slivers, skin, stage = (int(m[i]) for i in (3, 4, 5, 6))
    if skin == 0 or stage == 0:
        errors.append("%s: skin %d, stage %d pixels" % (name, skin, stage))
    sizes = [x.split(":")[2] for x in m[7].split(",") if x != "-"]   # (x:y:pixels, an s behind a slit's, then the colour round it)
    px = sum(int(x.rstrip("s")) for x in sizes if a.slivers or not x.endswith("s"))
    g = groups.setdefault(name.rsplit("_", 1)[0], [0, 0, 0, 0, 0, []])
    found = patches + (slivers if a.slivers else 0)
    g[0] += 1; g[1] += bool(found); g[2] += found; g[3] += px; g[4] += slivers
    if found:
        g[5].append("%s at %s s: %s" % (name.rsplit("_", 1)[1], m[2], m[7]))
for name, g in sorted(groups.items()):
    if not a.quiet or g[1]:
        print("%s: frames %d with patches %d patches %d px %d slivers %d%s" % (name, *g[:5], "  [" + "; ".join(g[5][:4]) + "]" if g[5] else ""))
if a.frames and len(frames) != a.frames:
    errors.append("%d frames, not %d" % (len(frames), a.frames))
bad = sum(g[1] for g in groups.values())
print("%d frames, %d with a patch of skin inside a garment, %d patches, %d slivers%s" % (len(frames), bad, sum(g[2] for g in groups.values()), sum(g[4] for g in groups.values()),
                                                                                       "" if a.slivers else " (not counted)"))
for e in errors[:10]:
    print("ERROR", e)
sys.exit(2 if errors or not frames else 1 if bad else 0)