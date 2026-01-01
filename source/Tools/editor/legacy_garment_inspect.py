# Reads what the legacy garments are made of, in the retrieval project that holds the Bridge downloads (headless commandlet, read only):
# per garment mesh its LODs, vertices, sections and material slots; per master material its textures and parameter names; per
# character the garment material instances it wears with every value that differs from the master's.
#   Tools\run_editor_cmd.ps1 -Project <the retrieval project>.uproject -Script Tools\editor\legacy_garment_inspect.py
#       -ScriptArgs "<out json>|<legacy_garment_catalogue.json>"
import json
import os
import traceback

import unreal

ARGS = os.environ.get("MWH_ARGS", "").split("|")
OUT, CATALOGUE = ARGS[0], ARGS[1]
MEL = unreal.MaterialEditingLibrary
SKM_SUB = unreal.get_editor_subsystem(unreal.SkeletalMeshEditorSubsystem)
report = {"meshes": {}, "masters": {}, "instances": {}, "errors": []}


def err(where, e):
    report["errors"].append("%s: %s" % (where, e))


def asset_path(obj):
    return obj.get_path_name().split(".")[0] if obj else None


def mesh_info(path):
    skm = unreal.EditorAssetLibrary.load_asset(path)
    info = {"path": path}
    try:
        n = SKM_SUB.get_lod_count(skm)
        info["lods"] = n
        info["verts"] = [SKM_SUB.get_num_verts(skm, i) for i in range(n)]
    except Exception as e:  # noqa: BLE001
        err("lods " + path, e)
    info["slots"] = [{"slot": str(m.material_slot_name), "material": asset_path(m.material_interface),
                      "class": m.material_interface.get_class().get_name() if m.material_interface else None} for m in skm.get_editor_property("materials")]
    b = skm.get_bounds()
    info["bounds_origin"] = [b.origin.x, b.origin.y, b.origin.z]
    info["bounds_extent"] = [b.box_extent.x, b.box_extent.y, b.box_extent.z]
    sk = skm.get_editor_property("skeleton")
    info["skeleton"] = asset_path(sk)
    try:
        info["num_bones"] = len(skm.get_editor_property("ref_skeleton")) if False else None
    except Exception:  # noqa: BLE001
        pass
    return info


def master_info(path):
    m = unreal.EditorAssetLibrary.load_asset(path)
    info = {"path": path, "class": m.get_class().get_name()}
    try:
        if isinstance(m, unreal.MaterialInstanceConstant):
            # an instance: its own overrides, then the chain up to the material that has the nodes
            info.update(instance_values(path))
            chain = []
            root = m
            while isinstance(root, unreal.MaterialInstanceConstant):
                root = root.get_editor_property("parent")
                chain.append(asset_path(root))
            info["chain"] = chain
            m = root
        if isinstance(m, unreal.Material):
            info["root"] = asset_path(m)
            info["blend_mode"] = str(m.get_editor_property("blend_mode"))
            info["shading_model"] = str(m.get_editor_property("shading_model")) if m.has_editor_property("shading_model") else None
            info["two_sided"] = m.get_editor_property("two_sided")
            info["textures"] = [asset_path(t) for t in MEL.get_used_textures(m)]
            info["texture_params"] = [str(n) for n in MEL.get_texture_parameter_names(m)]
            info["scalar_params"] = [str(n) for n in MEL.get_scalar_parameter_names(m)]
            info["vector_params"] = [str(n) for n in MEL.get_vector_parameter_names(m)]
            info["static_switches"] = [str(n) for n in MEL.get_static_switch_parameter_names(m)]
    except Exception as e:  # noqa: BLE001
        err("master " + path, e)
    return info


def instance_values(mi_path):
    mi = unreal.EditorAssetLibrary.load_asset(mi_path)
    out = {"path": mi_path, "class": mi.get_class().get_name()}
    if not isinstance(mi, unreal.MaterialInstanceConstant):
        return out
    out["parent"] = asset_path(mi.get_editor_property("parent"))
    try:
        # the parameters the instance overrides: its own arrays
        out["scalars"] = {str(p.parameter_info.name): p.parameter_value for p in mi.get_editor_property("scalar_parameter_values")}
        out["vectors"] = {str(p.parameter_info.name): [p.parameter_value.r, p.parameter_value.g, p.parameter_value.b, p.parameter_value.a]
                          for p in mi.get_editor_property("vector_parameter_values")}
        out["textures"] = {str(p.parameter_info.name): asset_path(p.parameter_value) for p in mi.get_editor_property("texture_parameter_values")}
        sp = mi.get_editor_property("static_parameters") if mi.has_editor_property("static_parameters") else None
        if sp is not None:
            out["switches"] = {str(p.parameter_info.name): p.value for p in sp.static_switch_parameters}
    except Exception as e:  # noqa: BLE001
        err("instance " + mi_path, e)
    return out


try:
    cat = json.load(open(CATALOGUE, encoding="utf-8"))
    reg = unreal.AssetRegistryHelpers.get_asset_registry()
    reg.scan_paths_synchronous(["/Game/MetaHumans"], True)
    for g in cat["garments"]:
        if not g.get("has_mesh"):
            continue
        try:
            report["meshes"][g["key"]] = mesh_info(g["main_mesh"])
            report["meshes"][g["key"]]["worn_by"] = g.get("worn_by", [])
        except Exception as e:  # noqa: BLE001
            err("mesh " + g["key"], e)
    # the masters of Common/Materials/<garment>
    for d in sorted(set(s["material"] for m in report["meshes"].values() for s in m["slots"] if s["material"])):
        report["masters"][d] = master_info(d)
    # every garment material instance in the characters' own folders
    for a in reg.get_assets_by_path("/Game/MetaHumans", recursive=True):
        p = str(a.package_name)
        parts = p.split("/")
        if len(parts) > 5 and parts[3] != "Common" and parts[4] == "Materials" and str(a.asset_class_path.asset_name) in ("MaterialInstanceConstant", "Material"):
            n = parts[-1]
            if n.startswith(("M_btm", "M_f_top", "M_m_top", "M_top", "M_shs", "M_f_", "M_m_", "M_cl")) or len(parts) > 6:
                report["instances"].setdefault(parts[3], []).append(instance_values(p))
    unreal.log("MWH legacy garment inspect: %d meshes, %d masters, %d characters" % (len(report["meshes"]), len(report["masters"]), len(report["instances"])))
except Exception as e:  # noqa: BLE001
    report["errors"].append(traceback.format_exc())
    unreal.log_error("MWH inspect failed: " + str(e))
os.makedirs(os.path.dirname(OUT), exist_ok=True)
with open(OUT, "w", encoding="utf-8") as f:
    json.dump(report, f, indent=1)
