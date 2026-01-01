# The Creator's face physics asset on the game's face mesh (H1): the Creator gives its face mesh PHYS_Face
# (MetaHumanCharacterSkelMeshUtils.cpp, PopulateSkelMeshData), and its grooms' simulation collides with those bodies (Epic's
# Niagara solver natively, the MwhHairSim plugin in the browser: both read the groom's target mesh's physics asset). The face
# bake (MwhBakeFace) copies the face mesh without it; this copies PHYS_Face into the game's face folder and sets it on
# SKM_MwhFace. Editor Python, headless:
#   Tools\run_editor_cmd.ps1 -Script Tools\editor\face_physics.py -ScriptArgs "<report json>"
import json
import os
import traceback

import unreal

ARGS = os.environ.get("MWH_ARGS", "").split("|")
SRC = "/MetaHumanCharacter/Face/PHYS_Face"
DST = "/Game/MetaWebHuman/Face/PHYS_MwhFace"
MESH = "/Game/MetaWebHuman/Face/SKM_MwhFace"
EAL = unreal.EditorAssetLibrary
report = {}
try:
    # (a commandlet's registry knows only what it scanned: the plugin's face folder and the game's)
    unreal.AssetRegistryHelpers.get_asset_registry().scan_paths_synchronous(["/MetaHumanCharacter/Face", "/Game/MetaWebHuman/Face"], True)
    mesh = unreal.load_asset(MESH)
    if EAL.does_asset_exist(DST):
        phys = unreal.load_asset(DST)
        report["copied"] = False
    else:
        phys = EAL.duplicate_asset(SRC, DST)
        report["copied"] = phys is not None
    if not mesh or not phys:
        raise RuntimeError("cannot load the face mesh or the physics asset copy")
    mesh.set_editor_property("physics_asset", phys)
    # what the copy references outside the game's content (physical materials): reported, the cook must be able to take them
    deps = unreal.AssetRegistryHelpers.get_asset_registry().get_dependencies(
        DST, unreal.AssetRegistryDependencyOptions(include_soft_package_references=True, include_hard_package_references=True))
    report["dependencies"] = [str(d) for d in (deps or [])]
    # (its bodies are reported by the game: the hair solvers log the collision bodies they took, "MWHHAIR ... bodies=N")
    report["saved_physics"] = EAL.save_asset(DST, only_if_is_dirty=False)
    report["saved_mesh"] = EAL.save_asset(MESH, only_if_is_dirty=False)
    report["mesh_physics_asset"] = mesh.get_editor_property("physics_asset").get_path_name()
except Exception as e:  # noqa: BLE001
    report["error"] = repr(e)
    report["tb"] = traceback.format_exc()
out = ARGS[0] if ARGS and ARGS[0] else os.path.join(unreal.Paths.project_saved_dir(), "H1", "face_physics.json")
os.makedirs(os.path.dirname(out), exist_ok=True)
with open(out, "w", encoding="utf-8") as fh:
    json.dump(report, fh, indent=1, default=str)
unreal.log("MWH face physics -> " + out)
