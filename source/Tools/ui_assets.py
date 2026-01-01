"""Copies the Creator's picture tiles into the project as loose files the game reads on demand (Content/MwhUi).

The Creator's tool panels show pictures: the lighting environments, the eye presets, the iris patterns, the eye and lip makeup, the
blush, the eyelashes, the freckles, the skin accent regions, the teeth diagram, the viewport toolbar's icons, the Blend tool's circle
and the 18 fixed (compatibility) bodies of Body Params. They are plain
PNG files in the MetaHumanCharacter plugin's Content/UI folder. The game does not cook them: it reads the PNG it needs when a panel
shows it (Source/MetaWebHuman/MwhUiImages.cpp), so a visit that never opens that panel fetches nothing. Large tiles are scaled down
to what a tile shows (the Creator draws its tiles 112 px across).

Usage: python -I Tools/ui_assets.py [--engine <UE root>] [--out <project>/Content/MwhUi]
"""
import argparse
import os
import sys

from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
PLUGIN_UI = os.path.join("Engine", "Plugins", "MetaHuman", "MetaHumanCharacter", "Content", "UI")

# (folder under UI, name filter or None for all PNG files, longest side to scale down to, or 0 to keep)
GROUPS = [
    ("Viewport", None, 0),
    ("Viewport/Studio", None, 256),
    ("EyesIris", ["Iris_thumbnail_%03d" % n for n in range(1, 10)], 192),
    ("EyeMakeup", None, 192),
    ("BlushMakeup", None, 192),
    ("LipsMakeup", None, 192),
    ("Eyelashes", None, 192),
    ("Freckles", None, 192),
    ("SkinAccentRegions", None, 0),
    ("Teeth", None, 0),
    ("ParametricBody", None, 0),
    ("Common", ["TileView_Selector"], 0),
    # (the Blend tool's circle, 512 px as authored, drawn 155 across: SMwhCreatorPanel::BlendSlotsRow)
    ("Common", ["BlendTool_Circle"], 310),
]
SINGLE = ["SkinToneCrosshair"]
# the Body Params tool's 18 fixed (compatibility) body pictures (Style.cpp "Legacy.Body.<type>", 128 px), from UI/Icons into FixedBody
FIXED_BODIES = ["%s_%s_%s" % (g, h, w) for g in ("f", "m") for h in ("srt", "med", "tal") for w in ("unw", "nrw", "ovw")]


def find_engine():
    paths = os.path.join(HERE, "local_paths.json")
    if os.path.exists(paths):
        import json
        with open(paths, encoding="utf-8-sig") as f:
            return json.load(f)["MWH_ENGINE"]
    return None


def copy_one(src, dst, side):
    im = Image.open(src)
    im.load()
    if side and max(im.size) > side:
        scale = side / float(max(im.size))
        im = im.resize((max(1, round(im.size[0] * scale)), max(1, round(im.size[1] * scale))), Image.LANCZOS)
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    im.save(dst, "PNG", optimize=True)
    return im.size


def eye_presets(engine, out, side=192):
    """The Creator's 12 eye preset thumbnails. They are texture assets (Content/Tools/EyePresets/T_EyePreset_NNN.uasset) whose source
    picture is stored in the package as a JPEG: the picture is cut out of the file (from its JPEG start to its end marker) and saved as
    PNG at the tile size. Returns the number written."""
    import io
    src_dir = os.path.join(engine, "Engine", "Plugins", "MetaHuman", "MetaHumanCharacter", "Content", "Tools", "EyePresets")
    written = 0
    for number in range(1, 13):
        path = os.path.join(src_dir, "T_EyePreset_%03d.uasset" % number)
        if not os.path.exists(path):
            print("missing", path)
            continue
        with open(path, "rb") as f:
            data = f.read()
        start = data.find(b"\xff\xd8\xff")
        end = data.rfind(b"\xff\xd9")
        if start < 0 or end < start:
            print("no JPEG in", path)
            continue
        im = Image.open(io.BytesIO(data[start:end + 2]))
        im.load()
        im = im.convert("RGB")
        if max(im.size) > side:
            scale = side / float(max(im.size))
            im = im.resize((max(1, round(im.size[0] * scale)), max(1, round(im.size[1] * scale))), Image.LANCZOS)
        dst = os.path.join(out, "EyePresets", "Eye_%02d.png" % number)
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        im.save(dst, "PNG", optimize=True)
        written += 1
    return written


def preset_bodies(engine, out):
    """The Creator's body thumbnails of its presets (the Presets panel's Face / Body toggle). A preset package carries four thumbnails in its
    thumbnail table: the character's own (Face), ThumbnailAux_Body, ThumbnailAux_CharacterBody and ThumbnailAux_Face. The table lists each
    object's path and the file offset of its picture (a width, a height, a size and the picture, a JPEG); the Body one is cut out, and put on a
    transparent canvas so that the tile's portrait crop (the picture's upper middle, MwhUi::PortraitUV: x 0.2 to 0.8, y 0 to 0.6) shows all
    of it. Returns the number written."""
    import io
    import re
    import struct
    src_dir = os.path.join(engine, "Engine", "Plugins", "MetaHuman", "MetaHumanCharacter", "Content", "Optional", "Presets")
    written = 0
    for name in sorted(os.listdir(src_dir)):
        if not name.endswith(".uasset"):
            continue
        preset = name[:-7]
        with open(os.path.join(src_dir, name), "rb") as f:
            data = f.read()
        # (an FString: its length with the terminating zero, then the characters)
        key = (preset + ":ThumbnailAux_Body").encode() + b"\x00"
        at = data.find(struct.pack("<i", len(key)) + key)
        if at < 0:
            print("no body thumbnail entry in", name)
            continue
        offset = struct.unpack_from("<i", data, at + 4 + len(key))[0]
        start = data.find(b"\xff\xd8\xff", offset, offset + 64)
        end = data.find(b"\xff\xd9", start)
        if start < 0 or end < 0:
            print("no picture at", offset, "in", name)
            continue
        im = Image.open(io.BytesIO(data[start:end + 2]))
        im.load()
        im = im.convert("RGB")
        width, height = im.size
        canvas = Image.new("RGBA", (round(width / 0.6), round(height / 0.6)), (0, 0, 0, 0))
        canvas.paste(im, (round(canvas.size[0] * 0.2), 0))
        dst = os.path.join(out, "PresetBodies", preset + ".png")
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        canvas.save(dst, "PNG", optimize=True)
        written += 1
    return written


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--engine", default=find_engine())
    ap.add_argument("--out", default=os.path.join(HERE, "..", "Content", "MwhUi"))
    args = ap.parse_args()
    if not args.engine:
        sys.exit("no engine root (--engine or Tools/local_paths.json MWH_ENGINE)")
    root = os.path.join(args.engine, PLUGIN_UI)
    out = os.path.abspath(args.out)
    total, count = 0, 0
    jobs = []
    for folder, names, side in GROUPS:
        d = os.path.join(root, *folder.split("/"))
        if not os.path.isdir(d):
            print("missing folder", d)
            continue
        for f in sorted(os.listdir(d)):
            stem, ext = os.path.splitext(f)
            if ext.lower() != ".png" or not os.path.isfile(os.path.join(d, f)):
                continue
            if names is not None and stem not in names:
                continue
            jobs.append((os.path.join(d, f), os.path.join(out, *folder.split("/"), stem + ".png"), side))
    for name in SINGLE:
        jobs.append((os.path.join(root, name + ".png"), os.path.join(out, name + ".png"), 0))
    for name in FIXED_BODIES:
        jobs.append((os.path.join(root, "Icons", name + ".png"), os.path.join(out, "FixedBody", name + ".png"), 0))
    for src, dst, side in jobs:
        if not os.path.exists(src):
            print("missing", src)
            continue
        copy_one(src, dst, side)
        total += os.path.getsize(dst)
        count += 1
    # the engine's own eyedropper icon (the colour picker's button; SColorPicker's SEyeDropperButton)
    dropper = os.path.join(args.engine, "Engine", "Content", "Slate", "Icons", "eyedropper_16px.png")
    if os.path.exists(dropper):
        copy_one(dropper, os.path.join(out, "Icons", "EyeDropper.png"), 0)
        count += 1
    count += eye_presets(args.engine, out)
    count += preset_bodies(args.engine, out)
    print("%d pictures, %.2f MiB, in %s" % (count, total / 1048576.0, out))


if __name__ == "__main__":
    main()
