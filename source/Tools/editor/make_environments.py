# The MetaHuman Creator's lighting environments as the game's streamed levels (/Game/MetaWebHuman/Environments/L_Env_<Name>)
# and the empty persistent level they stream into (/Game/MetaWebHuman/Maps/L_MwhCreator). Editor Python, run headless:
#   Tools\run_editor_cmd.ps1 -Script Tools\editor\make_environments.py -ScriptArgs "scan|<scan json>"
#   Tools\run_editor_cmd.ps1 -Script Tools\editor\make_environments.py -ScriptArgs "build|<texture stats json>|<report json>"
#   Tools\run_editor_cmd.ps1 -Script Tools\editor\make_environments.py -ScriptArgs "rotator|<report json>"
#   Tools\run_editor_cmd.ps1 -Script Tools\editor\make_environments.py -ScriptArgs "rects|<texture stats json>|<report json>"
# (rotator: on levels built before build tagged them, the MwhLightRotator tag on the lights under the Creator's
# LightMouseRotator, which the character's light rotation turns)
# scan lists the rect lights' source textures (MwhAnimData -Mode=TextureStats measures them); build makes the levels:
#  - the Creator's level for the environment, its L_BaseEnvironment sublevel merged in: the half-sphere backdrop (a plain static
#    mesh on lighting channels 0-2, as the Creator's blueprint has it, in the Creator's default grey) and the post-process volume
#    (every override the Creator sets, its Epic profile's tone curve 1.0; the GI and reflection methods left to the project)
#  - the Creator's light-rig blueprints (editor-only interfaces) removed; their lights keep the world transforms the Creator shows
#    at its default camera and are tagged MwhLightRig (the game turns them with the camera's yaw, as the Creator's rig follows
#    its viewport camera)
#  - the AirGlow plane (an additive glow 2 m behind the subject, M_BackGlow) kept as the Creator shows it: it hangs from the
#    Creator's camera-yaw rig, so it is tagged MwhLightRig too (it lightens the backdrop behind the head and the body:
#    Docs/PARITY_SKIN.md)
#  - sky lights lit nothing in the Creator: its preview scene (a plain FPreviewScene) never processes sky captures, so the
#    Portrait sky light's cubemap is never captured; here it stays in the level with bAffectsWorld off (Docs/PARITY_SKIN.md)
#  - transmission on every light (the Creator's Epic effects quality); every other light flag as the Creator's level has it (no
#    deep shadows: the hair's shadows and transmittance come from the engine's hair voxels, natively and in the browser)
#  - textured rect lights keep the Creator's source texture (a /Game copy), and carry its mean linear colour as an MwhRectMean
#    tag: where the platform cannot draw a textured rect light (the web desktop tier) the game drops the texture and scales the
#    light by that mean instead (MwhStage.cpp). "rects" does this on levels built before (they had lost the texture)
#  - every plugin asset the level uses is copied to /Game/MetaWebHuman/Environments/Dependencies
import json
import os
import traceback

import unreal

ARGS = os.environ.get("MWH_ARGS", "").split("|")
MODE = ARGS[0] if ARGS and ARGS[0] else "scan"
SRC = "/MetaHumanCharacter/LightingEnvironments/"
DST = "/Game/MetaWebHuman/Environments/"
DEPS = DST + "Dependencies/"
PERSISTENT = "/Game/MetaWebHuman/Maps/L_MwhCreator"
ENVS = ["Studio", "Split", "Fireside", "Moonlight", "Tungsten", "Portrait", "RedLantern", "TextureBooth"]
RIG_CLASSES = ("OrbitCameraYawConstraint_C", "LightMouseRotator_C")
eas = unreal.get_editor_subsystem(unreal.EditorActorSubsystem)
EAL = unreal.EditorAssetLibrary
MEL = unreal.MaterialEditingLibrary


def v2l(v):
    return [round(v.x, 3), round(v.y, 3), round(v.z, 3)]


def lights():
    out = []
    for a in eas.get_all_level_actors():
        for c in a.get_components_by_class(unreal.LightComponentBase):
            out.append((a, c))
    return out


def under_rig(actor, classes=RIG_CLASSES):
    p = actor.get_attach_parent_actor()
    while p is not None:
        if p.get_class().get_name() in classes:
            return True
        p = p.get_attach_parent_actor()
    return False


def rotator_labels():
    """The lights of the open Creator level under its LightMouseRotator (they turn with the character's light rotation)"""
    return sorted(a.get_actor_label() for a, _ in lights() if under_rig(a, ("LightMouseRotator_C",)))


def tag_rotator():
    """Tags MwhLightRotator on the built levels' rig lights that the Creator hangs under its LightMouseRotator"""
    out = {}
    for env in ENVS:
        unreal.EditorLoadingAndSavingUtils.load_map(SRC + env)
        labels = set(rotator_labels())
        # the rotator's own yaw in the level as authored (the levels hold the lights at it: the light rotation adds to it)
        yaws = [a.root_component.get_editor_property("relative_rotation").yaw for a in eas.get_all_level_actors()
                if a.get_class().get_name() == "LightMouseRotator_C"]
        world = unreal.EditorLoadingAndSavingUtils.load_map(DST + "L_Env_" + env)
        tagged = []
        for a in eas.get_all_level_actors():
            tags = list(a.get_editor_property("tags"))
            if a.get_actor_label() in labels and unreal.Name("MwhLightRig") in tags:
                if unreal.Name("MwhLightRotator") not in tags:
                    a.set_editor_property("tags", tags + [unreal.Name("MwhLightRotator")])
                tagged.append(a.get_actor_label())
        out[env] = {"rotator_lights": sorted(labels), "tagged": sorted(tagged), "rotator_authored_yaw": yaws,
                    "saved": unreal.EditorLoadingAndSavingUtils.save_map(world, DST + "L_Env_" + env)}
    return out


def localize(obj, report):
    """A /Game copy of a plugin asset (materials with their parents and textures), made once"""
    if obj is None:
        return None
    path = obj.get_path_name()
    if not path.startswith("/MetaHumanCharacter/"):
        return obj
    dest = DEPS + obj.get_name()
    if not EAL.does_asset_exist(dest):
        copy = EAL.duplicate_loaded_asset(obj, dest)
        if not copy:
            report.setdefault("errors", []).append("cannot copy " + path)
            return obj
        report.setdefault("copied", []).append(path)
        if isinstance(copy, unreal.StaticMesh):
            for i in range(len(copy.get_editor_property("static_materials"))):
                m = copy.get_material(i)
                if m and m.get_path_name().startswith("/MetaHumanCharacter/"):
                    copy.set_material(i, localize(m, report))
        if isinstance(copy, unreal.MaterialInstanceConstant):
            parent = copy.get_editor_property("parent")
            if parent and parent.get_path_name().startswith("/MetaHumanCharacter/"):
                MEL.set_material_instance_parent(copy, localize(parent, report))
            for name in MEL.get_texture_parameter_names(copy):
                tex = MEL.get_material_instance_texture_parameter_value(copy, name)
                if tex and tex.get_path_name().startswith("/MetaHumanCharacter/"):
                    MEL.set_material_instance_texture_parameter_value(copy, name, localize(tex, report))
        EAL.save_asset(dest, only_if_is_dirty=False)
    return unreal.load_asset(dest)


def rect_mean_tag(mean):
    """The tag that carries a textured rect light's mean linear colour, for the platforms that cannot draw its texture"""
    return unreal.Name("MwhRectMean=" + ",".join(f"{x:.5f}" for x in mean))


def textured_rects(stats, report):
    """On the built levels: every rect light the Creator gives a source texture gets it back (a /Game copy), with the
    Creator's own colour and intensity, and its texture's mean linear colour as an MwhRectMean tag. The game substitutes
    the mean where the platform cannot draw a textured rect light (MwhStage.cpp, mwh.Stage.TexturedRectLights); natively
    the light is the Creator's"""
    out = {}
    for env in ENVS:
        unreal.EditorLoadingAndSavingUtils.load_map(SRC + env)
        creator = {}
        for a, c in lights():
            if isinstance(c, unreal.RectLightComponent) and c.get_editor_property("source_texture"):
                # (plain values: the Creator's world goes when the next level loads, and its structs with it)
                col = c.get_editor_property("light_color")
                creator[a.get_actor_label()] = (c.get_editor_property("source_texture").get_path_name(), (col.r, col.g, col.b, col.a),
                                                float(c.get_editor_property("intensity")))
        path = DST + "L_Env_" + env
        world = unreal.EditorLoadingAndSavingUtils.load_map(path)
        done = []
        for a, c in lights():
            if not isinstance(c, unreal.RectLightComponent) or a.get_actor_label() not in creator:
                continue
            tex_path, col, intensity = creator[a.get_actor_label()]
            s = stats.get(tex_path) or stats.get(tex_path.split(".")[0]) or {}
            mean = [float(s.get("r", 0)), float(s.get("g", 0)), float(s.get("b", 0))]
            if max(mean) <= 0:
                report.setdefault("errors", []).append(f"{env} {a.get_actor_label()}: no texture statistics for {tex_path}")
                continue
            c.set_editor_property("source_texture", localize(unreal.load_asset(tex_path), report))
            c.set_editor_property("light_color", unreal.Color(r=col[0], g=col[1], b=col[2], a=col[3]))
            c.set_editor_property("intensity", intensity)
            tags = [t for t in a.get_editor_property("tags") if not str(t).startswith("MwhRectMean=")]
            a.set_editor_property("tags", tags + [rect_mean_tag(mean)])
            done.append({"label": a.get_actor_label(), "texture": c.get_editor_property("source_texture").get_path_name(),
                         "color": list(col[:3]), "intensity": intensity, "texture_mean_linear": [round(x, 5) for x in mean]})
        out[env] = {"rect_lights": done, "saved": unreal.EditorLoadingAndSavingUtils.save_map(world, path) if done else False}
    return out


def scan():
    out = {}
    for env in ENVS:
        unreal.EditorLoadingAndSavingUtils.load_map(SRC + env)
        rects = []
        for a, c in lights():
            if isinstance(c, unreal.RectLightComponent):
                st = c.get_editor_property("source_texture")
                rects.append({"label": a.get_actor_label(), "texture": st.get_path_name() if st else None,
                              "intensity": c.get_editor_property("intensity")})
        out[env] = rects
    return out


def build(env, stats, report):
    lr = {}
    world = unreal.EditorLoadingAndSavingUtils.load_map(SRC + env)
    base_prefix = SRC + "L_BaseEnvironment."
    actors = eas.get_all_level_actors()
    base = [a for a in actors if a.get_path_name().startswith(base_prefix)]
    bg = next(a for a in base if a.get_class().get_name().startswith("BP_HalfSphereBackground"))
    bg_comp = bg.get_components_by_class(unreal.StaticMeshComponent)[0]
    bg_xf = bg_comp.get_world_transform()
    bg_mesh = bg_comp.get_editor_property("static_mesh")
    bg_mat = bg_comp.get_material(0)
    # the blueprint's construction script may give the backdrop a dynamic instance (it sets the background colour): its parent
    while isinstance(bg_mat, unreal.MaterialInstanceDynamic):
        bg_mat = bg_mat.get_editor_property("parent")
    lr["backdrop_material"] = bg_mat.get_path_name() if bg_mat else None
    ppv_src = next(a for a in base if isinstance(a, unreal.PostProcessVolume))
    src_pp = ppv_src.get_editor_property("settings")
    pp = unreal.PostProcessSettings()
    copied = []
    for name in dir(src_pp):
        if name.startswith("override_"):
            try:
                if src_pp.get_editor_property(name):
                    key = name[len("override_"):]
                    pp.set_editor_property(key, src_pp.get_editor_property(key))
                    pp.set_editor_property(name, True)
                    copied.append(key)
            except Exception as e:  # noqa: BLE001
                lr.setdefault("pp_copy_errors", []).append(f"{name}: {repr(e)[:80]}")
    lr["pp_overrides"] = copied
    ppv_props = {k: ppv_src.get_editor_property(k) for k in ("unbound", "priority", "blend_weight")}
    # the lights the Creator hangs on its orbit-camera rig (before the rig goes)
    rig_labels = set(a.get_actor_label() for a in actors if not a.get_path_name().startswith(base_prefix) and under_rig(a))
    rotator = set(rotator_labels())

    path = DST + "L_Env_" + env
    # (an existing level is not overwritten: the editor cannot always delete a loaded world; delete the .umap files first)
    if EAL.does_asset_exist(path) and not EAL.delete_asset(path):
        raise RuntimeError("cannot replace " + path + ": delete the environment .umap files before a build")
    if not unreal.EditorLoadingAndSavingUtils.save_map(world, path):
        raise RuntimeError("save as failed " + path)
    world = unreal.EditorLoadingAndSavingUtils.load_map(path)
    for lv in unreal.EditorLevelUtils.get_levels(world):
        if lv.get_path_name().startswith(base_prefix):
            unreal.EditorLevelUtils.remove_level_from_world(lv)
    for _ in range(3):
        for a in eas.get_all_level_actors():
            p = a.get_attach_parent_actor()
            if p is not None and p.get_class().get_name() in RIG_CLASSES:
                a.detach_from_actor(unreal.DetachmentRule.KEEP_WORLD, unreal.DetachmentRule.KEEP_WORLD, unreal.DetachmentRule.KEEP_WORLD)
    removed = []
    for a in eas.get_all_level_actors():
        cls = a.get_class().get_name()
        label = a.get_actor_label()
        if cls in RIG_CLASSES or cls in ("PlayerStart", "CameraActor"):
            removed.append(f"{label} [{cls}]")
            eas.destroy_actor(a)
    lr["removed"] = removed

    rig = []
    for a in eas.get_all_level_actors():
        if a.get_actor_label() in rig_labels and (isinstance(a, unreal.Light) or a.get_actor_label().startswith("AirGlow")):
            # (MwhLightRotator: under the Creator's LightMouseRotator, turned by the character's light rotation too)
            extra = [unreal.Name("MwhLightRotator")] if a.get_actor_label() in rotator else []
            a.set_editor_property("tags", list(a.get_editor_property("tags")) + [unreal.Name("MwhLightRig")] + extra)
            # the game turns them with the camera
            a.root_component.set_mobility(unreal.ComponentMobility.MOVABLE)
            rig.append(a.get_actor_label())
    lr["rig_lights"] = rig
    # the Creator's preview scene never captures a sky light (nothing ticks its sky captures): it lights nothing there
    for a, c in lights():
        if isinstance(c, unreal.SkyLightComponent):
            c.set_editor_property("affects_world", False)
            lr.setdefault("sky_lights_off", []).append(a.get_actor_label())

    # plugin assets on the level's components: copies in /Game
    for a in eas.get_all_level_actors():
        if isinstance(a, unreal.StaticMeshActor):
            c = a.static_mesh_component
            c.set_static_mesh(localize(c.get_editor_property("static_mesh"), report))
            for i in range(c.get_num_materials()):
                m = c.get_material(i)
                if m:
                    c.set_material(i, localize(m, report))
        if isinstance(a, unreal.SkyLight):
            sc = a.light_component
            sc.set_editor_property("cubemap", localize(sc.get_editor_property("cubemap"), report))

    # the Creator's Epic effects: transmission on every light. Deep shadows stay as the Creator's level has them (off): a light
    # with a deep shadow map uses it for hair instead of the hair voxels, which light the hair as the Creator does
    rects = []
    for a, c in lights():
        if isinstance(c, unreal.LightComponent):
            c.set_editor_property("transmission", True)
            lr.setdefault("deep_shadow_lights", []).extend([a.get_actor_label()] if c.get_editor_property("cast_deep_shadow") else [])
        if isinstance(c, unreal.RectLightComponent):
            st = c.get_editor_property("source_texture")
            entry = {"label": a.get_actor_label(), "texture": st.get_path_name() if st else None}
            if st:
                s = stats.get(st.get_path_name()) or stats.get(st.get_outer().get_path_name()) or {}
                mean = [float(s.get("r", 0)), float(s.get("g", 0)), float(s.get("b", 0))]
                if max(mean) > 0:
                    # the Creator's light as it is (natively the game draws its texture); its texture's mean linear colour as a
                    # tag, which the game substitutes where the platform cannot draw a textured rect light (MwhStage.cpp:
                    # intensity by the mean's largest channel, the colour tinted by the rest, so it emits what it did on average)
                    entry["texture_mean_linear"] = [round(x, 5) for x in mean]
                    c.set_editor_property("source_texture", localize(st, report))
                    a.set_editor_property("tags", [t for t in a.get_editor_property("tags") if not str(t).startswith("MwhRectMean=")]
                                          + [rect_mean_tag(mean)])
                else:
                    entry["error"] = "no texture statistics"
            rects.append(entry)
    lr["rect_lights"] = rects

    # the backdrop and the post-process volume from L_BaseEnvironment
    sma = eas.spawn_actor_from_class(unreal.StaticMeshActor, bg_xf.translation, bg_xf.rotation.rotator())
    sma.set_actor_label("HalfSphereBackground")
    smc = sma.static_mesh_component
    smc.set_mobility(unreal.ComponentMobility.MOVABLE)
    smc.set_static_mesh(localize(bg_mesh, report))
    smc.set_world_scale3d(bg_xf.scale3d)
    backdrop = localize(bg_mat, report)
    smc.set_material(0, backdrop)
    smc.set_editor_property("cast_shadow", True)
    smc.set_lighting_channels(True, True, True)
    # the Creator's default background colour (ViewportSettings.BackgroundColor = grey) on the backdrop's colour parameter
    if isinstance(backdrop, unreal.MaterialInstanceConstant):
        names = [n for n in MEL.get_vector_parameter_names(backdrop) if "olor" in str(n)]
        if len(names) == 1:
            MEL.set_material_instance_vector_parameter_value(backdrop, names[0], unreal.LinearColor(0.5, 0.5, 0.5, 1.0))
            MEL.update_material_instance(backdrop)
            EAL.save_asset(backdrop.get_path_name().split(".")[0], only_if_is_dirty=False)
        lr["backdrop_colour_params"] = [str(n) for n in names]
    ppv = eas.spawn_actor_from_class(unreal.PostProcessVolume, unreal.Vector(-20.0, -670.0, 160.0), unreal.Rotator(0, 0, 0))
    ppv.set_actor_label("PostProcessVolume_Creator")
    pp.set_editor_property("override_dynamic_global_illumination_method", False)
    pp.set_editor_property("override_reflection_method", False)
    pp.set_editor_property("override_tone_curve_amount", True)
    pp.set_editor_property("tone_curve_amount", 1.0)
    ppv.set_editor_property("settings", pp)
    for k, v in ppv_props.items():
        ppv.set_editor_property(k, v)

    lr["lights"] = []
    for a, c in lights():
        e = {"label": a.get_actor_label(), "class": c.get_class().get_name(), "loc": v2l(c.get_world_location()),
             "intensity": c.get_editor_property("intensity")}
        if isinstance(c, unreal.LightComponent):
            e["shadows"] = c.get_editor_property("cast_shadows")
            ch = c.get_editor_property("lighting_channels")
            e["channels"] = [ch.channel0, ch.channel1, ch.channel2]
        lr["lights"].append(e)
    lr["actors"] = sorted(f"{a.get_actor_label()} [{a.get_class().get_name()}]" for a in eas.get_all_level_actors())
    lr["saved"] = unreal.EditorLoadingAndSavingUtils.save_map(world, path)
    return lr


def make_persistent(report):
    if EAL.does_asset_exist(PERSISTENT):
        EAL.delete_asset(PERSISTENT)
    les = unreal.get_editor_subsystem(unreal.LevelEditorSubsystem)
    ok = les.new_level(PERSISTENT)
    if not ok:
        # (never save whatever world is open in its place)
        raise RuntimeError("cannot create " + PERSISTENT + ": delete its .umap file before a build")
    world = unreal.EditorLevelLibrary.get_editor_world()
    report["persistent"] = {"created": ok, "actors": sorted(f"{a.get_actor_label()} [{a.get_class().get_name()}]" for a in eas.get_all_level_actors()),
                            "saved": unreal.EditorLoadingAndSavingUtils.save_map(world, PERSISTENT)}


report = {"mode": MODE}
try:
    unreal.AssetRegistryHelpers.get_asset_registry().scan_paths_synchronous([SRC.rstrip("/"), "/Game"], True)
    if MODE == "scan":
        report["scan"] = scan()
        out = ARGS[1] if len(ARGS) > 1 and ARGS[1] else os.path.join(unreal.Paths.project_saved_dir(), "P6", "env_scan.json")
    elif MODE == "rotator":
        report["levels"] = tag_rotator()
        out = ARGS[1] if len(ARGS) > 1 and ARGS[1] else os.path.join(unreal.Paths.project_saved_dir(), "P5", "env_rotator.json")
    elif MODE == "rects":
        stats = json.load(open(ARGS[1], encoding="utf-8")).get("textures", {}) if len(ARGS) > 1 and ARGS[1] and os.path.exists(ARGS[1]) else {}
        report["levels"] = textured_rects(stats, report)
        out = ARGS[2] if len(ARGS) > 2 and ARGS[2] else os.path.join(unreal.Paths.project_saved_dir(), "P6", "env_rects.json")
    else:
        stats = {}
        if len(ARGS) > 1 and ARGS[1] and os.path.exists(ARGS[1]):
            stats = json.load(open(ARGS[1], encoding="utf-8")).get("textures", {})
        report["levels"] = {}
        for env in ENVS:
            try:
                report["levels"][env] = build(env, stats, report)
            except Exception as e:  # noqa: BLE001
                report["levels"][env] = {"error": repr(e), "tb": traceback.format_exc()}
        make_persistent(report)
        out = ARGS[2] if len(ARGS) > 2 and ARGS[2] else os.path.join(unreal.Paths.project_saved_dir(), "P6", "env_build.json")
except Exception as e:  # noqa: BLE001
    report["error"] = repr(e)
    report["tb"] = traceback.format_exc()
    out = os.path.join(unreal.Paths.project_saved_dir(), "P6", "env_error.json")
os.makedirs(os.path.dirname(out), exist_ok=True)
with open(out, "w", encoding="utf-8") as fh:
    json.dump(report, fh, indent=1, default=str)
unreal.log("MWH environments " + MODE + " -> " + out)
