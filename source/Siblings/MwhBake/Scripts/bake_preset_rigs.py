# Bakes the cloud auto-rig (JOINTS_AND_BLENDSHAPES) of every Core Data preset.
#
# Per preset, <out>\<Preset>\ receives:
#   face.dna                  DNA exactly as returned by the auto-rig service (cvar mh.Character.SaveAutoRiggedDNA)
#   face_applied.dna          the same DNA after the editor aligned it to the character body (what the editor stores)
#   body.dna                  body DNA of the character at rig time (local, not from the cloud)
#   autorig_request.pb.bin    the exact protobuf request that was POSTed (cvar MetaHuman.Cloud.Autorig.SaveProtobuffers)
#   request_*.f32 + autorig_request.json   that request decoded: conformed meshes, bind pose, solver coefficients, HF, scale
#   face_state.bin coefficients.f32 bind_pose.f32 state_vertices.f32 state_normals.f32 gizmos.f32 landmarks.f32
#                             face editing state at rig time (C++ unreal.MwhBakeLibrary.export_face_state)
#   preset_stored_face.dna / preset_stored_body.dna / preset_stored_face_state.bin   buffers shipped inside the preset asset
#   skin_settings.json        skin / face evaluation / head model / eyes / makeup settings of the preset
#   meta.json, DONE.json      summary; DONE.json is written last (resume marker)
#
# Arguments (MWH_ARGS):
#   --presets all | Ada,Bo     --init preset|duplicate     --rig-type JOINTS_AND_BLENDSHAPES|JOINTS_ONLY
#   --pause-min 5 --pause-max 10     --max-retries 2     --out <dir>
import argparse
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)) if "__file__" in globals() else os.path.join(os.environ.get("MWH_PROJECT_DIR", "."), "Scripts"))
import mwh_common as C  # noqa: E402

import json  # noqa: E402
import unreal  # noqa: E402

PKG = "/Game/MwhBake/Presets"


def done_ok(out_dir):
    done = C.load_json(os.path.join(out_dir, "DONE.json"), None)
    if not done:
        return False
    for f, sha in done.get("sha256", {}).items():
        p = os.path.join(out_dir, f)
        if not os.path.exists(p) or C.sha256_file(p) != sha:
            return False
    return True


def bake_one(name, a, progress):
    out = os.path.join(a.out, name)
    os.makedirs(out, exist_ok=True)
    sub = C.subsystem()
    preset = C.load_preset(name)
    if preset is None:
        raise RuntimeError(f"cannot load preset {name}")

    meta = {"preset": name, "init": a.init, "rig_type": a.rig_type}
    meta["preset_stored"] = json.loads(unreal.MwhBakeLibrary.export_stored_buffers(preset, out, "preset_stored_"))
    C.save_json(os.path.join(out, "skin_settings.json"), C.skin_settings_json(preset))

    t0 = time.time()
    if a.init == "duplicate":
        C.delete_asset(f"{PKG}/P_{name}")
        character = unreal.EditorAssetLibrary.duplicate_asset(f"{C.PRESET_DIR}/{name}", f"{PKG}/P_{name}")
        if not sub.try_add_object_to_edit(character):
            raise RuntimeError("try_add_object_to_edit failed")
    else:
        character = C.new_character(PKG, f"P_{name}")
        if not sub.try_add_object_to_edit(character):
            raise RuntimeError("try_add_object_to_edit failed")
        if not unreal.MwhBakeLibrary.initialize_from_preset(character, preset):
            raise RuntimeError("initialize_from_preset failed")
    meta["init_seconds"] = round(time.time() - t0, 2)

    try:
        meta["face_state"] = json.loads(unreal.MwhBakeLibrary.export_face_state(character, out))
        coeffs = list(sub.get_face_model_coefficients(character))
        meta["python_coefficients"] = len(coeffs)

        res = None
        for attempt in range(a.max_retries + 1):
            res = C.autorig(character, out, progress, a.rig_type)
            progress("autorig", preset=name, attempt=attempt, ok=res["ok"], seconds=res["seconds"])
            if res["ok"]:
                break
            time.sleep(60 * (attempt + 1))
        meta["autorig"] = res
        if not res or not res["ok"]:
            progress("preset_fail", preset=name)
            C.save_json(os.path.join(out, "meta.json"), meta)
            return False
    finally:
        if sub.is_object_added_for_editing(character):
            sub.remove_object_to_edit(character)
        C.delete_asset(character)

    C.save_json(os.path.join(out, "meta.json"), meta)
    files = [f for f in os.listdir(out) if f not in ("DONE.json",) and not f.endswith((".tmp", ".part"))]
    C.save_json(os.path.join(out, "DONE.json"), {"utc": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
                                                 "sha256": {f: C.sha256_file(os.path.join(out, f)) for f in files},
                                                 "bytes": {f: os.path.getsize(os.path.join(out, f)) for f in files}})
    progress("preset_ok", preset=name, autorig_seconds=res["seconds"],
             face_dna_bytes=res.get("face.dna_bytes"), out=out)
    return True


def main(progress):
    ap = argparse.ArgumentParser()
    ap.add_argument("--presets", default="all")
    ap.add_argument("--init", default="preset", choices=["preset", "duplicate"])
    ap.add_argument("--rig-type", default="JOINTS_AND_BLENDSHAPES")
    ap.add_argument("--pause-min", type=float, default=5.0)
    ap.add_argument("--pause-max", type=float, default=10.0)
    ap.add_argument("--max-retries", type=int, default=2)
    ap.add_argument("--out", default=os.path.join(C.CLOUD_ROOT, "rigs", "presets"))
    a = ap.parse_args(C.script_args())

    names = C.list_presets() if a.presets == "all" else [p.strip() for p in a.presets.split(",")]
    progress("plan", presets=names)
    C.enable_capture_cvars()
    if not C.cloud_login_ok(progress):
        progress("STOP_LOGIN_REQUIRED")
        return

    fails = 0
    for name in names:
        out = os.path.join(a.out, name)
        if done_ok(out):
            progress("skip_done", preset=name)
            continue
        ok = bake_one(name, a, progress)
        unreal.SystemLibrary.collect_garbage()
        fails = 0 if ok else fails + 1
        if fails >= 3:
            progress("STOP_TOO_MANY_FAILURES")
            return
        C.throttle(a.pause_min, a.pause_max)


C.run_main(os.environ.get("MWH_RUN_NAME", "preset_rigs"), main)
