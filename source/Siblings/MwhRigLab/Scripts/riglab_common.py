# Shared helpers for the rig-lab scripts that run inside UnrealEditor-Cmd -run=pythonscript (MwhRigLab project).
import json
import os
import random
import shlex
import shutil
import struct
import sys
import time
import traceback

import unreal

CLOUD_ROOT = os.environ.get("MWH_CLOUD") or os.path.join(os.environ.get("MWH_PROJECT_DIR", "."), "Saved", "Cloud")
ROOT = os.path.join(CLOUD_ROOT, "riglab")
LOG_DIR = os.path.join(ROOT, "logs")
PRESET_DIR = "/MetaHumanCharacter/Optional/Presets"
PRESET_FILES = os.path.join(os.environ["MWH_ENGINE"], "Engine", "Plugins", "MetaHuman", "MetaHumanCharacter", "Content", "Optional", "Presets")
PKG = "/Game/RigLab/Tmp"

# Results after which a run must stop instead of retrying (login expired, EULA, bad request)
FATAL_ERRORS = {"Unauthorized", "LoginFailed", "EulaNotAccepted", "InvalidArguments"}

L = unreal.MwhRigLabLibrary

# The protobuf decoder lives in the bake project (pure Python, no unreal calls at import time besides `import unreal`).
sys.path.insert(0, os.path.join(os.path.dirname(os.environ.get("MWH_PROJECT_DIR", ".")), "MwhBake", "Scripts"))   # mwh_common: the two projects sit side by side
import mwh_common as MC  # noqa: E402


def script_args():
    return shlex.split(os.environ.get("MWH_ARGS", ""), posix=True)


class Progress:
    """Append-only progress log (one JSON object per line) plus the UE log."""

    def __init__(self, name):
        os.makedirs(LOG_DIR, exist_ok=True)
        self.path = os.path.join(LOG_DIR, f"{name}.progress.jsonl")
        self.name = name

    def __call__(self, event, **fields):
        rec = {"t": time.strftime("%Y-%m-%dT%H:%M:%S"), "event": event}
        rec.update(fields)
        line = json.dumps(rec, default=str)
        with open(self.path, "a", encoding="utf-8") as f:
            f.write(line + "\n")
        unreal.log(f"[RIGLAB:{self.name}] {line}")


def load_json(path, default=None):
    try:
        with open(path, "r", encoding="utf-8") as f:
            return json.load(f)
    except (OSError, ValueError):
        return default


def save_json(path, obj):
    tmp = path + ".tmp"
    with open(tmp, "w", encoding="utf-8") as f:
        json.dump(obj, f, indent=1, default=str)
    os.replace(tmp, path)


def read_f32(path):
    with open(path, "rb") as f:
        data = f.read()
    return list(struct.unpack(f"<{len(data) // 4}f", data))


def write_f32(path, values):
    with open(path, "wb") as f:
        f.write(struct.pack(f"<{len(values)}f", *values))


def console(cmd):
    unreal.SystemLibrary.execute_console_command(None, cmd)


def subsystem():
    return unreal.get_editor_subsystem(unreal.MetaHumanCharacterEditorSubsystem)


def list_presets():
    return sorted(f[:-7] for f in os.listdir(PRESET_FILES) if f.endswith(".uasset"))


def load_preset(name):
    return unreal.load_asset(f"{PRESET_DIR}/{name}.{name}")


def new_character(asset_name):
    full = f"{PKG}/{asset_name}"
    if unreal.EditorAssetLibrary.does_asset_exist(full):
        unreal.EditorAssetLibrary.delete_asset(full)
    tools = unreal.AssetToolsHelpers.get_asset_tools()
    return tools.create_asset(asset_name=asset_name, package_path=PKG, asset_class=unreal.MetaHumanCharacter,
                              factory=unreal.new_object(type=unreal.MetaHumanCharacterFactoryNew))


class EditedCharacter:
    """Context manager: a fresh character added for editing, removed and deleted on exit."""

    def __init__(self, asset_name):
        self.asset_name = asset_name
        self.character = None

    def __enter__(self):
        self.character = new_character(self.asset_name)
        if not subsystem().try_add_object_to_edit(self.character):
            raise RuntimeError("try_add_object_to_edit failed")
        return self.character

    def __exit__(self, *exc):
        sub = subsystem()
        if self.character is not None:
            if sub.is_object_added_for_editing(self.character):
                sub.remove_object_to_edit(self.character)
            full = f"{PKG}/{self.asset_name}"
            if unreal.EditorAssetLibrary.does_asset_exist(full):
                unreal.EditorAssetLibrary.delete_asset(full)
        unreal.SystemLibrary.collect_garbage()
        return False


def enable_capture_cvars():
    console("MetaHuman.Cloud.Autorig.SaveProtobuffers 1")
    console("MetaHuman.Cloud.Autorig.UseDdc 0")


def cloud_login_ok(progress, timeout=120.0):
    res = json.loads(L.check_cloud_login(timeout))
    progress("login_check", **res)
    return bool(res.get("logged_in"))


PROJECT_DIR = os.environ.get("MWH_PROJECT_DIR", ".")


def _pb_files():
    return {f: os.path.getmtime(os.path.join(PROJECT_DIR, f))
            for f in os.listdir(PROJECT_DIR) if f.endswith(".pb.bin")}


def move(src, dst):
    """Cross-drive safe move: copy to dst.part, rename, delete src."""
    shutil.copyfile(src, dst + ".part")
    os.replace(dst + ".part", dst)
    os.remove(src)


RIG_TYPES = {"JOINTS_ONLY": 0, "JOINTS_AND_BLENDSHAPES": 1}
REFINEMENT = {"NONE": 0, "MEDIUM": 1}


def send_request(request_dir, out_dir, progress, rig_type="JOINTS_ONLY", refinement="NONE", export_layers=2, timeout=900.0):
    """One cloud auto-rig call from a request directory; moves face.dna + the exact protobuf into out_dir."""
    os.makedirs(out_dir, exist_ok=True)
    before = _pb_files()
    dna = os.path.join(out_dir, "face.dna")
    res = json.loads(L.autorig_raw(request_dir, dna, RIG_TYPES[rig_type], REFINEMENT[refinement], export_layers, timeout))
    new_pb = [f for f, m in _pb_files().items() if f not in before or m > before[f]]
    if new_pb:
        newest = max(new_pb, key=lambda f: os.path.getmtime(os.path.join(PROJECT_DIR, f)))
        pb_dst = os.path.join(out_dir, "autorig_request.pb.bin")
        move(os.path.join(PROJECT_DIR, newest), pb_dst)
        res["request_sha1"] = newest.split(".")[0]
        for f in new_pb:
            p = os.path.join(PROJECT_DIR, f)
            if f != newest and os.path.exists(p):
                os.remove(p)
        with open(pb_dst, "rb") as f:
            req = MC.decode_autorig_request(f.read())
        res["request_meta"] = {k: v for k, v in req.items() if k not in ("meshes", "parameters")}
        res["request_meta"]["coefficients"] = len(req.get("parameters", {}).get("solver_coefficients", []))
    if res.get("ok"):
        res["face_dna_sha256"] = MC.sha256_file(dna)
    res["rig_type"] = rig_type
    res["refinement"] = refinement
    progress("autorig_raw", request=request_dir, **{k: v for k, v in res.items() if k != "request_meta"})
    return res


def throttle(pause_min, pause_max, progress=None):
    s = random.uniform(pause_min, pause_max)
    if progress:
        progress("pause", seconds=round(s, 1))
    time.sleep(s)


def run_main(name, main):
    progress = Progress(name)
    progress("start", args=script_args(), pid=os.getpid())
    try:
        main(progress)
        progress("end")
    except Exception as e:  # noqa: BLE001 - unattended run: log everything
        progress("crash", error=repr(e), tb=traceback.format_exc())
        raise
