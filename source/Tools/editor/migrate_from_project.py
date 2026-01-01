# Migrates packages from the project this editor runs in into another project's Content folder, with every /Game
# dependency (hard and soft), keeping the package paths (as the editor's Migrate command does). Editor Python, read only
# for the source project. Packages outside /Game that the set references are reported (the game cannot load them
# unless the target project has them too).
# MWH_ARGS: "<destination Content folder>|<report json>|<package>|<package>..."
import json
import os
import shutil
import traceback

import unreal

args = [a for a in os.environ.get("MWH_ARGS", "").split("|")]
dest_content, report_path, roots = args[0], args[1], [a for a in args[2:] if a]
rep = {"roots": roots, "dest": dest_content}


def main():
    reg = unreal.AssetRegistryHelpers.get_asset_registry()
    reg.scan_paths_synchronous(["/Game"], True)
    opts = unreal.AssetRegistryDependencyOptions(include_soft_package_references=True, include_hard_package_references=True,
                                                 include_searchable_names=False, include_soft_management_references=False,
                                                 include_hard_management_references=False)
    todo, seen, outside = list(roots), set(), {}
    while todo:
        pkg = todo.pop()
        if pkg in seen:
            continue
        seen.add(pkg)
        for d in reg.get_dependencies(pkg, opts) or []:
            d = str(d)
            if d.startswith("/Game/"):
                todo.append(d)
            elif not d.startswith("/Script/") and not d.startswith("/Engine/"):
                outside.setdefault(d, []).append(pkg)
    content = unreal.Paths.convert_relative_path_to_full(unreal.Paths.project_content_dir())
    copied, missing = [], []
    for pkg in sorted(seen):
        rel = pkg[len("/Game/"):]
        found = False
        for ext in (".uasset", ".umap", ".uexp", ".ubulk", ".uptnl"):
            src = os.path.join(content, rel + ext)
            if os.path.exists(src):
                dst = os.path.join(dest_content, rel + ext)
                os.makedirs(os.path.dirname(dst), exist_ok=True)
                shutil.copy2(src, dst)
                copied.append(rel + ext)
                found = True
        if not found:
            missing.append(pkg)
    rep.update(packages=len(seen), files=len(copied), missing=missing, outside=outside,
               bytes=sum(os.path.getsize(os.path.join(dest_content, c)) for c in copied), list=sorted(seen))

    # the actors of each migrated map (to see what the level brings: cameras, lights, volumes, helper blueprints)
    maps = {}
    for pkg in roots:
        if reg.get_assets_by_package_name(pkg) and any(str(a.asset_class_path.asset_name) == "World" for a in reg.get_assets_by_package_name(pkg)):
            world = unreal.EditorLoadingAndSavingUtils.load_map(pkg)
            acts = []
            for a in unreal.get_editor_subsystem(unreal.EditorActorSubsystem).get_all_level_actors():
                r = {"name": a.get_actor_label(), "class": a.get_class().get_name(), "loc": str(a.get_actor_location())}
                if isinstance(a, unreal.CameraActor):
                    r["auto_activate"] = str(a.get_editor_property("auto_activate_for_player"))
                acts.append(r)
            maps[pkg] = acts
    rep["map_actors"] = maps


try:
    main()
except Exception as e:  # noqa: BLE001
    rep["error"] = repr(e)
    rep["tb"] = traceback.format_exc()
os.makedirs(os.path.dirname(report_path), exist_ok=True)
with open(report_path, "w", encoding="utf-8") as f:
    json.dump(rep, f, indent=1, default=str)
unreal.log("MWH migrate done -> " + report_path)
