# Imports the underwear styles' masks (Tools/ux/underwear_masks.py) and a flat normal map as textures under /Game/MetaWebHuman/Underwear
# (the game picks a style by swapping the skin materials' Underwear_Mask, and binds the flat normal in the place of the cloth's
# normal, so the underwear is a flat print on the skin): the body's masks, the face material's own masks of the styles with a top of
# their own, and the print's colours (each style's on the body, and on the head for a style with a top: hems and straps continue across
# the seam between the two materials). Each mask takes the texture settings of the Creator's own mask
# (T_Underwear_M), a colour the same in sRGB; the flat normal those of the Creator's underwear normal, without mips. Editor Python, run headless:
#   Tools\run_editor_cmd.ps1 -Script Tools\editor\underwear_styles.py -ScriptArgs "<folder with mask_<style>.png>|<report json>"
import json
import os
import struct
import traceback
import zlib

import unreal

ARGS = os.environ.get("MWH_ARGS", "").split("|")
SRC = ARGS[0] if ARGS and ARGS[0] else ""
OUT = ARGS[1] if len(ARGS) > 1 and ARGS[1] else os.path.join(unreal.Paths.project_saved_dir(), "UX", "underwear_styles.json")
EAL = unreal.EditorAssetLibrary
DEST = "/Game/MetaWebHuman/Underwear"
MASK_SETTINGS_FROM = "/Game/MetaWebHuman/Creator/Textures/Shared/1K/T_Underwear_M"
NORMAL_SETTINGS_FROM = "/Game/MetaWebHuman/Creator/Textures/Shared/1K/T_Chr0000_Body_Underwear_N"
STYLES = {"sports_set": "T_Uw_Mask_SportsSet", "briefs": "T_Uw_Mask_Briefs", "bra_thong": "T_Uw_Mask_BraThong", "bikini": "T_Uw_Mask_Bikini",
          "thong": "T_Uw_Mask_Thong", "none": "T_Uw_Mask_None"}
# the face material's masks of the styles with a top of their own (head_<style>.png: the straps over the shoulders, B only), the
# body print's colour of every style (color_<style>.png, sRGB) and the head's of a style with a top (headcolor_<style>.png, sRGB)
HEAD_MASKS = {"bra_thong": "T_Uw_HeadMask_BraThong", "bikini": "T_Uw_HeadMask_Bikini"}
COLORS = {"sports_set": "T_Uw_Color_SportsSet", "briefs": "T_Uw_Color_Briefs", "bra_thong": "T_Uw_Color_BraThong", "bikini": "T_Uw_Color_Bikini",
          "thong": "T_Uw_Color_Thong"}
HEAD_COLORS = {"sports_set": "T_Uw_HeadColor_SportsSet", "bra_thong": "T_Uw_HeadColor_BraThong", "bikini": "T_Uw_HeadColor_Bikini"}
KEEP = ["compression_settings", "srgb", "lod_group", "mip_gen_settings", "max_texture_size", "never_stream", "flip_green_channel",
        "compression_no_alpha", "filter", "address_x", "address_y"]
report = {"source": SRC, "textures": []}


def png_flat_normal(path, size=4):
    # a flat tangent-space normal (0.5, 0.5, 1.0), 8 bit RGB
    raw = b"".join(b"\x00" + bytes([128, 128, 255]) * size for _ in range(size))

    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)

    with open(path, "wb") as fh:
        fh.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", size, size, 8, 2, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b""))


def import_texture(png, name, settings_from, overrides):
    template = unreal.load_asset(settings_from)
    if not template:
        raise RuntimeError("no asset " + settings_from)
    settings = {}
    for k in KEEP:
        try:
            settings[k] = template.get_editor_property(k)
        except Exception:  # noqa: BLE001
            pass
    task = unreal.AssetImportTask()
    task.filename = png
    task.destination_path = DEST
    task.destination_name = name
    task.replace_existing = True
    task.replace_existing_settings = True
    task.automated = True
    task.save = False
    unreal.AssetToolsHelpers.get_asset_tools().import_asset_tasks([task])
    path = DEST + "/" + name
    tex = unreal.load_asset(path)
    if not tex:
        raise RuntimeError("not imported: " + path)
    for k, v in settings.items():
        tex.set_editor_property(k, v)
    for k, v in overrides.items():
        tex.set_editor_property(k, v)
    tex.set_editor_property("max_texture_size", 0)   # (the source's size: 2k)
    EAL.save_asset(path, only_if_is_dirty=False)
    report["textures"].append({"asset": path, "file": os.path.basename(png), "size": [tex.blueprint_get_size_x(), tex.blueprint_get_size_y()],
                               "settings": {k: str(tex.get_editor_property(k)) for k in settings}})


try:
    if not SRC or not os.path.isdir(SRC):
        raise RuntimeError("no source folder: " + SRC)
    for style, name in STYLES.items():
        import_texture(os.path.join(SRC, "mask_%s.png" % style), name, MASK_SETTINGS_FROM, {})
    for style, name in HEAD_MASKS.items():
        import_texture(os.path.join(SRC, "head_%s.png" % style), name, MASK_SETTINGS_FROM, {})
    for files, names in (("color_%s.png", COLORS), ("headcolor_%s.png", HEAD_COLORS)):
        for style, name in names.items():
            # (the compression first: a mask's compression turns sRGB off when it is set, so sRGB set before it does not stay)
            import_texture(os.path.join(SRC, files % style), name, MASK_SETTINGS_FROM,
                           {"compression_settings": unreal.TextureCompressionSettings.TC_DEFAULT, "srgb": True})
    flat = os.path.join(SRC, "flat_normal.png")
    png_flat_normal(flat)
    import_texture(flat, "T_Uw_FlatNormal", NORMAL_SETTINGS_FROM, {"mip_gen_settings": unreal.TextureMipGenSettings.TMGS_NO_MIPMAPS, "never_stream": True})
except Exception as e:  # noqa: BLE001
    report["error"] = repr(e)
    report["tb"] = traceback.format_exc()
os.makedirs(os.path.dirname(OUT), exist_ok=True)
with open(OUT, "w", encoding="utf-8") as fh:
    json.dump(report, fh, indent=1, default=str)
unreal.log("MWH underwear_styles -> " + OUT)
