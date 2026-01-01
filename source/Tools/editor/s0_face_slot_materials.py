"""S0: keep the R0 sample's Ada textures out of the cook (Docs/S0_RELEASE.md, size ledger).

The live face mesh (/Game/MetaWebHuman/Face/SKM_MwhFace, P2's bake) names the sample's baked Ada material instances in its slots
(Tools/editor/face_materials.json). The game never draws them: UMwhFaceAppearance::Init sets every slot to an instance of the
Creator's preview material at start (MwhFaceAppearance.cpp). Their textures (the sample's baked head, eye and teeth maps, about
110 MB) were still cooked into the start-up container, because the mesh references the instances.

The mesh itself is left alone (its derived-data key is part of every groom binding's: changing its slots would rebuild all 95
bindings and every groom container). Instead each sample instance in a slot is re-parented to the Creator material the game
puts in that slot, and its own parameter values are cleared: the instances stay where the mesh names them, and reference only
content the game cooks anyway.

Run headless: Tools\\run_editor_cmd.ps1 -Script Tools\\editor\\s0_face_slot_materials.py -ScriptArgs "<report json>"
"""
import json
import os

import unreal

MESH = "/Game/MetaWebHuman/Face/SKM_MwhFace"
SAMPLE = "/Game/MetaHumans/"
CREATOR = "/Game/MetaWebHuman/Creator/"
# slot -> the Creator parent MwhFaceAppearance.cpp gives it (keep in step with SkinParents and Init there)
SLOT_PARENT = {
    "head_shader_shader": "Materials/MI_Skin_Head_UI_LOD0",
    "head_LOD1_shader_shader": "Materials/MI_Skin_Head_UI_LOD1",
    "head_LOD2_shader_shader": "Materials/MI_Skin_Head_UI_LOD2",
    "head_LOD3_shader_shader": "Materials/MI_Skin_Head_UI_LOD3",
    "head_LOD4_shader_shader": "Materials/MI_Skin_Head_UI_LOD4",
    "head_LOD57_shader_shader": "Materials/MI_Skin_Head_UI_LOD57",
    "eyeLeft_shader_shader": "Materials/MI_Eye_Left_MHC",
    "eyeRight_shader_shader": "Materials/MI_Eye_Right_MHC",
    "eyeshell_shader_shader": "Lookdev_UHM/Eye/Materials/MI_eye_occlusion_unified",
    "eyeEdge_shader_shader": "Lookdev_UHM/Eye/Materials/MI_eye_lacrimal_fluid_unified",
    "teeth_shader_shader": "Materials/MI_Teeth_MHC_UI",
    "eyelashes_shader_shader": "Materials/MI_Eyelashes_LowerLODs",
    "eyelashes_HiLOD_shader_shader": "Materials/MI_Eyelashes_HigherLODs",
}


def creator(rel):
    path = CREATOR + rel
    return path + "." + path.rsplit("/", 1)[1]


out_path = os.environ.get("MWH_ARGS", "").strip() or os.path.join(unreal.Paths.project_saved_dir(), "S0", "face_slot_materials.json")
mesh = unreal.load_asset(MESH)
if not mesh:
    raise RuntimeError("no " + MESH)
report = {"mesh": MESH, "slots": []}
done = {}
for m in mesh.get_editor_property("materials"):
    slot = str(m.get_editor_property("material_slot_name"))
    mi = m.get_editor_property("material_interface")
    path = mi.get_path_name() if mi else None
    entry = {"slot": slot, "material": path}
    if not mi or not path.startswith(SAMPLE) or not isinstance(mi, unreal.MaterialInstanceConstant) or slot not in SLOT_PARENT:
        entry["action"] = "kept"
        report["slots"].append(entry)
        continue
    parent_path = creator(SLOT_PARENT[slot])
    if path in done:
        entry["action"] = "already re-parented to " + done[path]
        report["slots"].append(entry)
        continue
    parent = unreal.load_asset(parent_path)
    if not parent:
        raise RuntimeError("no Creator material " + parent_path)
    old_parent = mi.get_editor_property("parent")
    unreal.MaterialEditingLibrary.clear_all_material_instance_parameters(mi)
    mi.set_editor_property("parent", parent)
    unreal.MaterialEditingLibrary.update_material_instance(mi)
    if not unreal.EditorAssetLibrary.save_loaded_asset(mi, only_if_is_dirty=False):
        raise RuntimeError("could not save " + path)
    done[path] = parent_path
    entry["action"] = "re-parented"
    entry["old_parent"] = old_parent.get_path_name() if old_parent else None
    entry["new_parent"] = parent_path
    report["slots"].append(entry)
    unreal.log(f"MWH s0 slot {slot}: {path} -> parent {parent_path} (was {entry['old_parent']}), parameters cleared")
os.makedirs(os.path.dirname(out_path), exist_ok=True)
with open(out_path, "w", encoding="utf-8") as f:
    json.dump(report, f, indent=1)
unreal.log(f"MWH s0_face_slot_materials: {len(done)} instances re-parented -> {out_path}")
