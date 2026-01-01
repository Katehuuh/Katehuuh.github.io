# Imports the wardrobe tiles the game makes for the outfits the Creator gives no picture (Tools/ux/outfit_tile.py crops them from a
# native render of the outfit on the default body) as /Game/MetaWebHuman/Wardrobe/Tiles/T_Tile_<item>, which the Wardrobe panel shows
# for an outfit without a thumbnail of its own. UI textures: sRGB, no mips, never streamed. Editor Python, run headless:
#   Tools\run_editor_cmd.ps1 -Script Tools\editor\wardrobe_tiles.py -ScriptArgs "<folder with tile_<item>.png>|<report json>"
import glob
import json
import os
import traceback

import unreal

ARGS = os.environ.get("MWH_ARGS", "").split("|")
SRC = ARGS[0] if ARGS and ARGS[0] else ""
OUT = ARGS[1] if len(ARGS) > 1 and ARGS[1] else os.path.join(unreal.Paths.project_saved_dir(), "UX", "wardrobe_tiles.json")
DEST = "/Game/MetaWebHuman/Wardrobe/Tiles"
report = {"source": SRC, "tiles": []}
try:
    files = sorted(glob.glob(os.path.join(SRC, "tile_*.png")))
    if not files:
        raise RuntimeError("no tile_<item>.png in " + SRC)
    for png in files:
        item = os.path.splitext(os.path.basename(png))[0][len("tile_"):]
        name = "T_Tile_" + item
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
        tex.set_editor_property("compression_settings", unreal.TextureCompressionSettings.TC_DEFAULT)
        tex.set_editor_property("srgb", True)
        tex.set_editor_property("lod_group", unreal.TextureGroup.TEXTUREGROUP_UI)
        tex.set_editor_property("mip_gen_settings", unreal.TextureMipGenSettings.TMGS_NO_MIPMAPS)
        tex.set_editor_property("never_stream", True)
        unreal.EditorAssetLibrary.save_asset(path, only_if_is_dirty=False)
        report["tiles"].append({"asset": path, "file": os.path.basename(png), "size": [tex.blueprint_get_size_x(), tex.blueprint_get_size_y()]})
except Exception as e:  # noqa: BLE001
    report["error"] = repr(e)
    report["tb"] = traceback.format_exc()
os.makedirs(os.path.dirname(OUT), exist_ok=True)
with open(OUT, "w", encoding="utf-8") as fh:
    json.dump(report, fh, indent=1, default=str)
unreal.log("MWH wardrobe_tiles -> " + OUT)
