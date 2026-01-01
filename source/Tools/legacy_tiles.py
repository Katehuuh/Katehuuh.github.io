"""The Legacy group's picture tiles, made by the game itself (Docs/CONTENT_ROUND.md).

Steps apart, so the renders can be checked before the tiles are imported:

  python -I Tools/legacy_tiles.py names <Content folder> <names.txt>
      the Legacy group's names, read from the presets' library and the tiles there are (a tile that is made again).
  python -I Tools/legacy_tiles.py commands <names.txt> [--frame "mwh.frame bone head 90 95"]
      prints the comma separated mwh.* script for Tools/run_native.ps1 -Cmds: for each preset its pick, a wait for the character,
      the framing and a screenshot named tile_<name> (spaces as underscores), HUD off.
  python -I Tools/legacy_tiles.py crop <shots folder> <out folder> <names.txt> [--box x y size]
      cuts a square out of each shot, 256 x 256, as <out>/<name>.png (what MwhCreatorData -Mode=LegacyTiles imports).

names.txt: one preset name per line, as the library has them (the Legacy group's: "Ada (2021)").
Needs Pillow for crop."""
import argparse
import os
import sys


def safe(name):
    return name.replace(" ", "_")


def library_names(content):
    """the names in DA_MwhPresetLibrary (its saved strings) whose tile is in PresetsLegacy/Thumbnails (T_Preset_<name, spaces and dashes as _, no brackets>)"""
    import struct
    base = os.path.join(content, "MetaWebHuman")
    tiles = {f[len("T_Preset_"):-len(".uasset")] for f in os.listdir(os.path.join(base, "PresetsLegacy", "Thumbnails")) if f.startswith("T_Preset_") and f.endswith(".uasset")}
    data = open(os.path.join(base, "Presets", "DA_MwhPresetLibrary.uasset"), "rb").read()
    found, i = {}, 0
    while i < len(data) - 5:
        n = struct.unpack_from("<i", data, i)[0]
        if 3 <= n <= 40 and i + 4 + n <= len(data) and data[i + 3 + n] == 0 and all(32 <= c < 127 for c in data[i + 4:i + 3 + n]):
            name = data[i + 4:i + 3 + n].decode()
            asset = name.replace("-", "_").replace(" ", "_").replace("(", "").replace(")", "")
            if asset in tiles:
                found[asset] = name
            i += 4 + n
        else:
            i += 1
    return [found[k] for k in sorted(found)]


def commands(names, frame, wait):
    out = ["mwh.previewmaterial skin", "mwh.hud 0"]
    for name in names:
        out += ["mwh.preset " + safe(name), "mwh.wait %d" % wait, frame, "mwh.wait 2", "mwh.shot tile_" + safe(name)]
    out.append("mwh.quit")
    return ",".join(out)


def crop(shots, out, names, box):
    from PIL import Image
    x, y, size = box
    os.makedirs(out, exist_ok=True)
    missing = []
    for name in names:
        src = None
        for ext in (".png", ".jpg"):
            p = os.path.join(shots, "tile_" + safe(name) + ext)
            if os.path.exists(p):
                src = p
                break
        if not src:
            missing.append(name)
            continue
        Image.open(src).convert("RGB").crop((x, y, x + size, y + size)).resize((256, 256), Image.LANCZOS).save(os.path.join(out, name + ".png"))
    print("tiles: %d, missing: %s" % (len(names) - len(missing), missing))
    return 1 if missing else 0


def main():
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest="cmd", required=True)
    n = sub.add_parser("names")
    n.add_argument("content")
    n.add_argument("out")
    c = sub.add_parser("commands")
    c.add_argument("names")
    c.add_argument("--frame", default="mwh.frame bone head 90 95")
    c.add_argument("--wait", type=int, default=7)
    k = sub.add_parser("crop")
    k.add_argument("shots")
    k.add_argument("out")
    k.add_argument("names")
    k.add_argument("--box", nargs=3, type=int, default=[510, 90, 900])
    a = ap.parse_args()
    if a.cmd == "names":
        found = library_names(a.content)
        open(a.out, "w", encoding="utf-8").write("\n".join(found))
        print("names: %d" % len(found))
        return 0
    names = [n.strip() for n in open(a.names, encoding="utf-8-sig") if n.strip()]
    if a.cmd == "commands":
        print(commands(names, a.frame, a.wait))
        return 0
    return crop(a.shots, a.out, names, a.box)


if __name__ == "__main__":
    sys.exit(main())
