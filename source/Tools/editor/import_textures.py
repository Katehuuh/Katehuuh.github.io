# Puts PNG files into textures the project has already (headless commandlet): the picture changes, the asset's settings stay.
#   Tools\run_editor_cmd.ps1 -Project <uproject> -Script Tools\editor\import_textures.py -ScriptArgs "<file.png>=<package>|<file.png>=<package>..."
import os
import unreal

KEPT = ("compression_settings", "lod_group", "srgb", "mip_gen_settings", "max_texture_size", "never_stream", "virtual_texture_streaming", "lod_bias", "address_x", "address_y", "filter", "flip_green_channel",
        "power_of_two_mode", "compression_no_alpha", "defer_compression", "lossy_compression_amount", "compression_quality", "composite_texture", "composite_texture_mode")


def settings(tex):
    out = {}
    for name in KEPT:
        try:
            out[name] = tex.get_editor_property(name)
        except Exception:
            pass
    return out


for pair in [a for a in os.environ.get("MWH_ARGS", "").split("|") if a]:
    path, pkg = pair.split("=")
    tex = unreal.EditorAssetLibrary.load_asset(pkg)
    if not tex or not os.path.exists(path):
        unreal.log_error("MWH no texture or file: " + pair)
        continue
    before, size = settings(tex), (tex.blueprint_get_size_x(), tex.blueprint_get_size_y())
    task = unreal.AssetImportTask()
    task.filename = path
    task.destination_path, task.destination_name = pkg.rsplit("/", 1)
    task.replace_existing = True
    task.replace_existing_settings = False
    task.automated = True
    task.save = False
    task.factory = unreal.TextureFactory()
    unreal.AssetToolsHelpers.get_asset_tools().import_asset_tasks([task])
    tex = unreal.EditorAssetLibrary.load_asset(pkg)
    after = settings(tex)
    other = [n for n in before if after.get(n) != before[n]]
    for name in other:
        tex.set_editor_property(name, before[name])
    saved = unreal.EditorAssetLibrary.save_asset(pkg, only_if_is_dirty=False)
    unreal.log("MWH import %s <- %s size %s -> %s, settings put back: %s, saved=%s, %s" % (pkg, path, size, (tex.blueprint_get_size_x(), tex.blueprint_get_size_y()), other, saved,
                                                                                        {n: str(v) for n, v in settings(tex).items()}))