"""Full-body sheets of the legacy garments, and their wardrobe tiles (Docs/CONTENT_ROUND.md).

  python -I Tools/legacy_garment_sheets.py commands <garment> [<garment> ...]   the mwh.* script for Tools/run_native.ps1 -Cmds: each
      garment on an average, a heavy and a slim body (fixed types f_med_nrw, f_med_ovw, f_tal_unw as the secondary-motion round used),
      idle and with the arms raised (the range of motion clip at its arms-up time), a screenshot of each: <garment>_<body>_idle|arms
  python -I Tools/legacy_garment_sheets.py sheet <shots folder> <out folder> <garment> [<garment> ...]
      one sheet per garment: bodies in columns, idle above and arms raised below
  python -I Tools/legacy_garment_sheets.py gate [--bodies b,b,...] <garment> ...   the same script on all 18 body types (or those named), with an outfit check line
      (mwh.outfitcheck: the garment's vertices against the posed body, and how far its edges stretch) before each shot: the gate a garment is judged by
  python -I Tools/legacy_garment_sheets.py report <native run's log>               the outfit check lines as a table
  python -I Tools/legacy_garment_sheets.py grid <shots folder> <out folder> <garment> [b,b,...]   one sheet of the garment on the bodies, idle and arms raised side by side
  python -I Tools/legacy_garment_sheets.py tiles <garment> [<garment> ...]            the script for the tiles (one shot each on the average body)
  python -I Tools/legacy_garment_sheets.py croptiles <shots folder> <out folder> <garment> ...   256 x 256 tiles: tile_<garment>.png
Needs Pillow for sheet and croptiles."""
import os
import sys

BODIES = [("average", "f_med_nrw"), ("heavy", "f_med_ovw"), ("slim", "f_tal_unw")]
ARMS_UP = 18  # seconds into the range of motion clip: both arms straight up
KIND = {"Crewneckt": "top", "Hoodie": "top", "Shirt": "top", "Sweater": "top", "Cargopants": "bottom", "Jeans": "bottom", "Shorts": "bottom",
        "Slacks": "bottom", "Yogapants": "bottom", "FlaredSkirt": "skirt", "PleatedSkirt": "skirt", "SwingDress": "dress",
        "BellBlouse": "top", "PalazzoTrousers": "bottom",
        "WoolCoat": "dress", "HoodedCape": "dress"}   # (framed from the neck to the hem, as a dress; without a kind they were taken for shoes)
FRAMES = {"top": "mwh.frame bone spine_04 90 250", "bottom": "mwh.frame bone pelvis 90 330", "skirt": "mwh.frame bone pelvis 80 400", "dress": "mwh.frame bone spine_01 80 400", "shoes": "mwh.frame bone foot_l 70 105"}
FEET_FRAME = "mwh.frame bone foot_l 90 190"
# where the tile is cut from the 1920 x 1080 shot (x, y, size)
CUTS = {"top": (560, 140, 800), "bottom": (560, 140, 800), "skirt": (560, 230, 800), "dress": (510, 90, 900), "shoes": (560, 140, 800)}


def kind(g):
    return KIND.get(g, "shoes")


# every fixed body type of the Creator (the gate: a garment is judged on all of them, male and heavy ones included)
ALL_BODIES = [(b, b) for b in ("f_med_nrw", "f_med_ovw", "f_med_unw", "f_srt_nrw", "f_srt_ovw", "f_srt_unw", "f_tal_nrw", "f_tal_ovw", "f_tal_unw",
                               "m_med_nrw", "m_med_ovw", "m_med_unw", "m_srt_nrw", "m_srt_ovw", "m_srt_unw", "m_tal_nrw", "m_tal_ovw", "m_tal_unw")]


def commands(garments, bodies=None, check=False):
    """bodies: [(label, body type)]; check: an outfit check line (the posed garment against the posed body: Docs/CONTENT_ROUND.md) before each shot"""
    bodies = bodies or BODIES
    c = ["mwh.hud 0", "mwh.previewmaterial skin", "mwh.body", "mwh.wait 8"]
    for g in garments:
        # (shoes: the framing is on the feet, which a whole-body picture leaves at its edge)
        frame = FEET_FRAME if kind(g) == "shoes" else "mwh.frame body"
        if check and kind(g) == "bottom":
            frame = "mwh.frame bone pelvis 90 330"   # (the gate looks at the thighs and knees: the whole body is too small for a patch there)
        for label, body in bodies:
            c += ["mwh.bodytype " + body, "mwh.wait 7", "mwh.outfit " + g, "mwh.wait 3", "mwh.anim idle", frame, "mwh.wait 2"]
            c += (["mwh.outfitcheck %s_%s_idle" % (g, label)] if check else []) + ["mwh.shot %s_%s_idle" % (g, label)]
            c += ["mwh.anim range_of_motion %d" % ARMS_UP, frame, "mwh.wait 2"]
            c += (["mwh.outfitcheck %s_%s_arms" % (g, label)] if check else []) + ["mwh.shot %s_%s_arms" % (g, label), "mwh.anim none"]
    c.append("mwh.quit")
    return ",".join(c)


def report(log, garments=None):
    """The outfit check lines of a native run's log as a table: how many garment vertices lie more than 1 cm inside the posed body, the deepest, and
    how far the garment's edges stretch (a spike is a stretch of 3 or more): per garment, body and pose"""
    import re
    rows = []
    for line in open(log, encoding="utf-8", errors="replace"):
        m = re.search(r"MWH_OUTFIT_CHECK tag=(\S+) outfit=(\S+) size=(\S+) .*? vertices=(\d+) inside_05cm=(\d+) inside_1cm=(\d+) inside_2cm=(\d+) deepest_cm=([\d.]+) "
                      r"stretched_15=(\d+) stretched_2=(\d+) most_stretched=([\d.]+)", line)
        if m:
            tag = m.group(1)
            rows.append((tag, m.group(3), int(m.group(4)), int(m.group(5)), int(m.group(6)), int(m.group(7)), float(m.group(8)), int(m.group(9)), int(m.group(10)), float(m.group(11))))
    print("tag | size | vertices | in>0.5 | in>1 | in>2 | deepest | str>1.5 | str>2 | most")
    for r in rows:
        print(" | ".join(str(x) for x in r))
    return rows


def grid(shots, out, garment, bodies=None):
    """One sheet of a garment on every body: idle and arms raised side by side, bodies in columns of six rows"""
    from PIL import Image, ImageDraw
    bodies = bodies or ALL_BODIES
    os.makedirs(out, exist_ok=True)
    cw, ch = 210, 262
    cols = 3
    rows = (len(bodies) + cols - 1) // cols
    im = Image.new("RGB", (cols * cw * 2, rows * ch + 20), (16, 16, 16))
    d = ImageDraw.Draw(im)
    d.text((6, 4), garment, fill=(255, 255, 0))
    for n, (label, body) in enumerate(bodies):
        x0, y0 = (n % cols) * cw * 2, 20 + (n // cols) * ch
        for k, pose in enumerate(("idle", "arms")):
            p = os.path.join(shots, "%s_%s_%s.png" % (garment, label, pose))
            if os.path.exists(p):
                s = Image.open(p).convert("RGB").crop((540, 0, 1380, 1050)).resize((cw, ch), Image.LANCZOS)
                im.paste(s, (x0 + k * cw, y0))
        d.text((x0 + 4, y0 + 2), label, fill=(255, 255, 255))
    im.save(os.path.join(out, "grid_%s.jpg" % garment), quality=88)


def tiles(garments):
    # (one garment at a time over the Sports Set: since cycle 6 a top, a bottom and shoes are worn together, and the garment shot before would stay on;
    # the first wear waits for the garment material's shaders)
    c = ["mwh.hud 0", "mwh.previewmaterial skin", "mwh.body", "mwh.wait 8", "mwh.bodytype f_med_nrw", "mwh.wait 7", "mwh.outfit Hoodie", "mwh.wait 20"]
    for g in garments:
        c += ["mwh.outfit none", "mwh.wait 2", "mwh.outfit Underwear_SportsSet", "mwh.wait 3", "mwh.outfit " + g, "mwh.wait 12", FRAMES[kind(g)], "mwh.wait 3",
              "mwh.shot tilesrc_" + g]
    c.append("mwh.quit")
    return ",".join(c)


def sheet(shots, out, garments):
    from PIL import Image, ImageDraw
    os.makedirs(out, exist_ok=True)
    for g in garments:
        w, h = 560, 700
        im = Image.new("RGB", (w * 3, h * 2 + 24), (16, 16, 16))
        d = ImageDraw.Draw(im)
        d.text((8, 6), g, fill=(255, 255, 0))
        for col, (label, body) in enumerate(BODIES):
            for row, pose in enumerate(("idle", "arms")):
                p = os.path.join(shots, "%s_%s_%s.png" % (g, label, pose))
                if not os.path.exists(p):
                    continue
                s = Image.open(p).convert("RGB").crop((540, 0, 1380, 1050)).resize((w, h), Image.LANCZOS)
                im.paste(s, (col * w, 24 + row * h))
                d.text((col * w + 8, 28 + row * h), "%s (%s) %s" % (label, body, pose), fill=(255, 255, 255))
        im.save(os.path.join(out, "sheet_%s.jpg" % g), quality=88)
    print("sheets:", len(garments))


def croptiles(shots, out, garments):
    from PIL import Image
    os.makedirs(out, exist_ok=True)
    missing = []
    for g in garments:
        p = os.path.join(shots, "tilesrc_%s.png" % g)
        if not os.path.exists(p):
            missing.append(g)
            continue
        x, y, s = CUTS[kind(g)]
        Image.open(p).convert("RGB").crop((x, y, x + s, y + s)).resize((256, 256), Image.LANCZOS).save(os.path.join(out, "tile_%s.png" % g))
    print("tiles: %d, missing %s" % (len(garments) - len(missing), missing))
    return 1 if missing else 0


if __name__ == "__main__":
    a = sys.argv[1:]
    if a[0] == "commands":
        print(commands(a[1:]))
    elif a[0] == "gate":
        # gate [--bodies f_tal_ovw,m_tal_ovw,...] <garment> ...: every garment on all 18 body types (or the ones named), with the outfit check before each shot
        rest = a[1:]
        chosen = ALL_BODIES
        if rest and rest[0] == "--bodies":
            chosen = [(b, b) for b in rest[1].split(",")]
            rest = rest[2:]
        print(commands(rest, chosen, check=True))
    elif a[0] == "report":
        report(a[1])
    elif a[0] == "grid":
        # grid <shots> <out> <garment> [body,body,...]: one sheet of the garment on the bodies (default: all 18)
        grid(a[1], a[2], a[3], [(b, b) for b in a[4].split(",")] if len(a) > 4 else None)
    elif a[0] == "tiles":
        print(tiles(a[1:]))
    elif a[0] == "sheet":
        sheet(a[1], a[2], a[3:])
    elif a[0] == "croptiles":
        sys.exit(croptiles(a[1], a[2], a[3:]))
