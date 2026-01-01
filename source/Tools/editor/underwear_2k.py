# The body's underwear textures at the Creator's 2k: the MetaHuman cloud's 2k texture set carries the underwear maps at
# 2048 (the same maps for every character: compared on three), where the plugin ships them at 1k (Textures/Shared/1K), which
# the game copied. This imports the cloud's 2k maps over the game's copies, keeping each copy's texture settings, so every
# material keeps its references. Editor Python, run headless:
#   Tools\run_editor_cmd.ps1 -Script Tools\editor\underwear_2k.py -ScriptArgs "<folder>|<report json>"
# <folder>: a character's exported 2k body textures (the Creator's texture export names: *_Body_Body_Underwear_Basecolor.png,
# *_Body_Body_Underwear_Normal.png, *_Body_Body_Underwear_Mask.png, *_Body_Chest_Underwear_Basecolor.png,
# *_Body_Chest_Underwear_Normal.png)
import glob
import json
import os
import traceback

import unreal

ARGS = os.environ.get("MWH_ARGS", "").split("|")
SRC = ARGS[0] if ARGS and ARGS[0] else ""
OUT = ARGS[1] if len(ARGS) > 1 and ARGS[1] else os.path.join(unreal.Paths.project_saved_dir(), "P3", "underwear_2k.json")
EAL = unreal.EditorAssetLibrary
# the game's copies (P3's Creator textures; P4's body texture folder has its own copy of the body underwear normal)
TARGETS = {
    "Body_Body_Underwear_Basecolor": ["/Game/MetaWebHuman/Creator/Textures/Shared/1K/T_Chr0000_Body_Underwear_BC"],
    "Body_Body_Underwear_Normal": ["/Game/MetaWebHuman/Creator/Textures/Shared/1K/T_Chr0000_Body_Underwear_N",
                                   "/Game/MetaWebHuman/BodyTextures/Underwear/T_Chr0000_Body_Underwear_N"],
    "Body_Body_Underwear_Mask": ["/Game/MetaWebHuman/Creator/Textures/Shared/1K/T_Underwear_M"],
    "Body_Chest_Underwear_Basecolor": ["/Game/MetaWebHuman/Creator/Textures/Shared/1K/T_Chr0000_Chest_Underwear_BC"],
    "Body_Chest_Underwear_Normal": ["/Game/MetaWebHuman/Creator/Textures/Shared/1K/T_Chr0000_Chest_Underwear_N"],
}
KEEP = ["compression_settings", "srgb", "lod_group", "mip_gen_settings", "max_texture_size", "never_stream", "flip_green_channel",
        "compression_no_alpha", "filter", "address_x", "address_y"]

report = {"source": SRC, "textures": []}
try:
    if not SRC or not os.path.isdir(SRC):
        raise RuntimeError("no source folder: " + SRC)
    for kind, paths in TARGETS.items():
        files = glob.glob(os.path.join(SRC, "*_" + kind + ".png"))
        if len(files) != 1:
            raise RuntimeError(f"{kind}: {len(files)} files in {SRC}")
        for path in paths:
            old = unreal.load_asset(path)
            if not old:
                raise RuntimeError("no asset " + path)
            settings = {}
            for k in KEEP:
                try:
                    settings[k] = old.get_editor_property(k)
                except Exception:  # noqa: BLE001
                    pass
            before = [old.blueprint_get_size_x(), old.blueprint_get_size_y()]
            task = unreal.AssetImportTask()
            task.filename = files[0]
            task.destination_path = path.rsplit("/", 1)[0]
            task.destination_name = path.rsplit("/", 1)[1]
            task.replace_existing = True
            task.replace_existing_settings = False
            task.automated = True
            task.save = False
            unreal.AssetToolsHelpers.get_asset_tools().import_asset_tasks([task])
            tex = unreal.load_asset(path)
            for k, v in settings.items():
                tex.set_editor_property(k, v)
            # (the Creator's size: no cap below the source's)
            tex.set_editor_property("max_texture_size", 0)
            EAL.save_asset(path, only_if_is_dirty=False)
            report["textures"].append({"asset": path, "file": os.path.basename(files[0]), "before": before,
                                       "after": [tex.blueprint_get_size_x(), tex.blueprint_get_size_y()],
                                       "settings": {k: str(v) for k, v in settings.items()}})
except Exception as e:  # noqa: BLE001
    report["error"] = repr(e)
    report["tb"] = traceback.format_exc()
os.makedirs(os.path.dirname(OUT), exist_ok=True)
with open(OUT, "w", encoding="utf-8") as fh:
    json.dump(report, fh, indent=1, default=str)
unreal.log("MWH underwear_2k -> " + OUT)
