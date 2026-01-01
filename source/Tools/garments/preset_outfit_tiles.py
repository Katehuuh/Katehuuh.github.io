"""The Wardrobe's Legacy preset outfits tiles (Docs/CYCLE7.md, More garments): one shot per outfit of the outfit library's PresetOutfits, worn
alone over the Sports Set on the average body of its kind (f_med_nrw or m_med_nrw), framed from the chin to the feet.

  python -I Tools/garments/preset_outfit_tiles.py commands <jobs.json> <out cmds.txt>      the mwh.* script for Tools/run_native.ps1 -Cmds "mwh.scriptfile <cmds>"
  python -I Tools/garments/preset_outfit_tiles.py crop <shots folder> <jobs.json> <out folder>   256 x 256 tiles: tile_preset_<preset>.png
  python -I Tools/garments/preset_outfit_tiles.py sheet <tiles folder> <out.jpg>                  all tiles on one sheet, to look at

The outfits are the jobs file's presets (Tools/legacy_garment_jobs.py), one per distinct set and colours, named after the first preset by name, as
MwhWardrobeData -Mode=PresetOutfits names them. Needs Pillow for crop and sheet."""
import glob
import json
import os
import sys

# where the tile is cut from the 1920 x 1080 shot of "mwh.frame body": from the chin to the feet, square
CUT = (505, 140, 1415, 1050)


def outfits(jobs_path):
    """[(preset, set)] one per distinct set and colours, the first preset by name (MwhWardrobeData -Mode=PresetOutfits)"""
    jobs = json.load(open(jobs_path, encoding="utf-8"))
    seen, out = set(), []
    for p in sorted(jobs["presets"], key=lambda p: p["preset"]):
        key = json.dumps([p["set"], p["looks"]], sort_keys=True)
        if key not in seen:
            seen.add(key)
            out.append((p["preset"], p["set"]))
    return out


def commands(jobs_path, out):
    items = sorted(outfits(jobs_path), key=lambda o: (o[1][0], o[0]))
    c = ["mwh.hud 0", "mwh.previewmaterial skin", "mwh.body", "mwh.wait 8"]
    body = None
    for preset, s in items:
        want = "f_med_nrw" if s.startswith("f_") else "m_med_nrw"
        if want != body:
            c += ["mwh.outfit none", "mwh.bodytype " + want, "mwh.wait 10"]
            body = want
        c += ["mwh.outfit none", "mwh.wait 1", "mwh.presetoutfit " + preset, "mwh.wait 10", "mwh.frame body", "mwh.wait 2", "mwh.shot tilesrc_preset_" + preset]
    c += ["mwh.done", "mwh.quit"]
    open(out, "w", encoding="ascii").write("\n".join(c) + "\n")
    print(out, len(items), "outfits")


def crop(shots, jobs_path, out):
    from PIL import Image
    os.makedirs(out, exist_ok=True)
    missing = []
    for preset, _ in outfits(jobs_path):
        src = os.path.join(shots, "tilesrc_preset_%s.png" % preset)
        if not os.path.exists(src):
            missing.append(preset)
            continue
        Image.open(src).convert("RGB").crop(CUT).resize((256, 256), Image.LANCZOS).save(os.path.join(out, "tile_preset_%s.png" % preset))
    print("tiles in", out, "missing:", missing)


def sheet(tiles, out):
    from PIL import Image
    fs = sorted(glob.glob(os.path.join(tiles, "tile_preset_*.png")))
    cols = 10
    rows = (len(fs) + cols - 1) // cols
    o = Image.new("RGB", (cols * 128, rows * 128))
    for i, f in enumerate(fs):
        o.paste(Image.open(f).resize((128, 128)), ((i % cols) * 128, (i // cols) * 128))
    o.save(out, quality=88)
    print(out, len(fs))


if __name__ == "__main__":
    a = sys.argv[1:]
    {"commands": lambda: commands(a[1], a[2]), "crop": lambda: crop(a[1], a[2], a[3]), "sheet": lambda: sheet(a[1], a[2])}[a[0]]()
