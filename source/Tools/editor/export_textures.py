# Exports textures of the project this editor runs in to PNG (headless commandlet), to look at what a packed mask holds.
#   Tools\run_editor_cmd.ps1 -Project <uproject> -Script Tools\editor\export_textures.py -ScriptArgs "<out folder>|<package>|<package>..."
import os
import unreal

ARGS = os.environ.get("MWH_ARGS", "").split("|")
OUT = ARGS[0]
os.makedirs(OUT, exist_ok=True)
for pkg in [a for a in ARGS[1:] if a]:
    tex = unreal.EditorAssetLibrary.load_asset(pkg)
    if not tex:
        unreal.log_error("MWH no texture " + pkg)
        continue
    task = unreal.AssetExportTask()
    task.object = tex
    task.filename = os.path.join(OUT, pkg.split("/")[-1] + ".png")
    task.automated = True
    task.replace_identical = True
    task.prompt = False
    ok = unreal.Exporter.run_asset_export_task(task)
    unreal.log("MWH export %s -> %s ok=%s %sx%s" % (pkg, task.filename, ok, tex.blueprint_get_size_x(), tex.blueprint_get_size_y()))
