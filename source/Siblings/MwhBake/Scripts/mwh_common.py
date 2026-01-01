# Shared helpers for the MetaWebHuman cloud bake scripts (run inside UnrealEditor-Cmd -run=pythonscript).
import hashlib
import json
import os
import random
import shlex
import shutil
import struct
import time
import traceback

import unreal

PROJECT_DIR = os.environ.get("MWH_PROJECT_DIR", ".")   # set by Scripts/run_bake.ps1
CLOUD_ROOT = os.environ.get("MWH_CLOUD") or os.path.join(os.environ.get("MWH_PROJECT_DIR", "."), "Saved", "Cloud")
LOG_DIR = os.path.join(CLOUD_ROOT, "logs")
PRESET_DIR = "/MetaHumanCharacter/Optional/Presets"

# EFaceTextureType order (MetaHumanSDKRuntime/Public/MetaHumanTypes.h)
FACE_MAPS = ["Basecolor", "CM1", "CM2", "CM3", "Normal", "WM1", "WM2", "WM3", "Cavity"]

# Results after which the run must stop instead of retrying (login expired, EULA, bad request)
FATAL_ERRORS = {"Unauthorized", "LoginFailed", "EulaNotAccepted", "InvalidArguments"}


def script_args():
    """Arguments come through the MWH_ARGS environment variable (see run_bake.ps1)."""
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
        unreal.log(f"[MWH:{self.name}] {line}")


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def sha256_bytes(data):
    return hashlib.sha256(data).hexdigest()


PNG_SIG = b"\x89PNG\r\n\x1a\n"


def png_header(path):
    """Returns dict(width, height, bit_depth, color_type) from the IHDR chunk, or None if not a PNG."""
    with open(path, "rb") as f:
        head = f.read(33)
    if len(head) < 33 or head[:8] != PNG_SIG or head[12:16] != b"IHDR":
        return None
    w, h, bd, ct = struct.unpack(">IIBB", head[16:26])
    return {"width": w, "height": h, "bit_depth": bd, "color_type": ct}


def png_complete(path):
    """Cheap integrity check: PNG signature and an IEND chunk at the end."""
    size = os.path.getsize(path)
    if size < 57:
        return False
    with open(path, "rb") as f:
        if f.read(8) != PNG_SIG:
            return False
        f.seek(size - 12)
        tail = f.read(12)
    return tail[4:8] == b"IEND"


def load_json(path, default):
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


def throttle(pause_min, pause_max, progress=None):
    s = random.uniform(pause_min, pause_max)
    if progress:
        progress("pause", seconds=round(s, 1))
    time.sleep(s)


def console(cmd):
    unreal.SystemLibrary.execute_console_command(None, cmd)


def cloud_login_ok(progress, timeout=120.0):
    """Non-interactive login check. Never signs in. Returns True when a persistent login is valid."""
    res = json.loads(unreal.MwhBakeLibrary.check_cloud_login(timeout))
    progress("login_check", **res)
    return bool(res.get("logged_in"))


def subsystem():
    return unreal.get_editor_subsystem(unreal.MetaHumanCharacterEditorSubsystem)


PRESET_FILES = os.path.join(os.environ["MWH_ENGINE"], "Engine", "Plugins", "MetaHuman", "MetaHumanCharacter", "Content", "Optional", "Presets")


def list_presets():
    # The asset registry is not scanned for plugin content inside a commandlet (list_assets returns []),
    # so list the Core Data preset packages on disk.
    return sorted(f[:-7] for f in os.listdir(PRESET_FILES) if f.endswith(".uasset"))


def load_preset(name):
    return unreal.load_asset(f"{PRESET_DIR}/{name}.{name}")


def new_character(package_path, asset_name):
    """Creates a fresh UMetaHumanCharacter asset (deleting an old one with the same name)."""
    full = f"{package_path}/{asset_name}"
    if unreal.EditorAssetLibrary.does_asset_exist(full):
        unreal.EditorAssetLibrary.delete_asset(full)
    tools = unreal.AssetToolsHelpers.get_asset_tools()
    return tools.create_asset(asset_name=asset_name, package_path=package_path,
                              asset_class=unreal.MetaHumanCharacter,
                              factory=unreal.new_object(type=unreal.MetaHumanCharacterFactoryNew))


def delete_asset(obj_or_path):
    path = obj_or_path if isinstance(obj_or_path, str) else obj_or_path.get_path_name().split(".")[0]
    if unreal.EditorAssetLibrary.does_asset_exist(path):
        unreal.EditorAssetLibrary.delete_asset(path)


def struct_to_dict(s, depth=0):
    """Best-effort conversion of an unreal struct to plain JSON (editor properties only)."""
    if depth > 6:
        return str(s)
    if isinstance(s, (bool, int, float, str)) or s is None:
        return s
    if isinstance(s, unreal.EnumBase):
        return str(s.name) if hasattr(s, "name") else str(s)
    if isinstance(s, (list, tuple, unreal.Array)):
        return [struct_to_dict(x, depth + 1) for x in s]
    if isinstance(s, (dict, unreal.Map)):
        return {str(k): struct_to_dict(v, depth + 1) for k, v in s.items()}
    if isinstance(s, unreal.StructBase):
        out = {}
        for name in dir(s):
            if name.startswith("_"):
                continue
            try:
                v = s.get_editor_property(name)
            except Exception:
                continue
            if callable(v):
                continue
            out[name] = struct_to_dict(v, depth + 1)
        return out
    if isinstance(s, unreal.Object):
        return s.get_path_name()
    return str(s)


def skin_settings_json(character):
    ss = character.get_editor_property("skin_settings")
    return {
        "skin_settings": struct_to_dict(ss),
        "skin_settings_ue_text": ss.export_text(),
        "face_evaluation_settings": struct_to_dict(character.get_editor_property("face_evaluation_settings")),
        "head_model_settings": struct_to_dict(character.get_editor_property("head_model_settings")),
        "eyes_settings_ue_text": character.get_editor_property("eyes_settings").export_text(),
        "makeup_settings_ue_text": character.get_editor_property("makeup_settings").export_text(),
    }


# ----------------------------------------------------------------------------------------------
# Minimal protobuf decoder for metahuman_service_api.AutorigRequest (the exact auto-rig request bytes,
# dumped by the cvar MetaHuman.Cloud.Autorig.SaveProtobuffers). Schema:
# MetaHumanSDK/Source/MetaHumanSDKEditor/Private/Cloud/Proto/metahuman_service_api.proto
# ----------------------------------------------------------------------------------------------

def _varint(buf, i):
    shift = 0
    out = 0
    while True:
        b = buf[i]
        i += 1
        out |= (b & 0x7F) << shift
        if b < 0x80:
            return out, i
        shift += 7


def _fields(buf):
    i = 0
    n = len(buf)
    while i < n:
        key, i = _varint(buf, i)
        fno, wt = key >> 3, key & 7
        if wt == 0:
            v, i = _varint(buf, i)
        elif wt == 1:
            v = buf[i:i + 8]
            i += 8
        elif wt == 2:
            ln, i = _varint(buf, i)
            v = buf[i:i + ln]
            i += ln
        elif wt == 5:
            v = buf[i:i + 4]
            i += 4
        else:
            raise ValueError(f"unsupported wire type {wt}")
        yield fno, wt, v


def _vertex(buf):
    xyz = [0.0, 0.0, 0.0]
    for fno, wt, v in _fields(buf):
        if wt == 5 and 1 <= fno <= 3:
            xyz[fno - 1] = struct.unpack("<f", v)[0]
    return xyz


def _mesh(buf):
    verts = []
    for fno, wt, v in _fields(buf):
        if fno == 1 and wt == 2:
            verts.append(_vertex(v))
    return verts


def _packed_floats(chunks):
    out = []
    for wt, v in chunks:
        if wt == 2:
            out.extend(struct.unpack(f"<{len(v) // 4}f", v))
        elif wt == 5:
            out.append(struct.unpack("<f", v)[0])
    return out


def decode_autorig_request(data):
    req = {"meshes": {}, "parameters": {}, "quality": {}, "ue_version": {}}
    for fno, wt, v in _fields(data):
        if fno == 1:  # Head
            for hf, hwt, hv in _fields(v):
                if hf == 1:
                    req["meshes"]["face"] = _mesh(hv)
                elif hf == 2:  # Eyes
                    names = {1: "eye_left", 2: "eye_right", 3: "eye_edge", 4: "eye_shell", 5: "eye_lashes"}
                    for ef, ewt, ev in _fields(hv):
                        if ef in names:
                            req["meshes"][names[ef]] = _mesh(ev)
                elif hf == 3:
                    req["meshes"]["teeth"] = _mesh(hv)
                elif hf == 4:
                    req["meshes"]["cartilage"] = _mesh(hv)
                elif hf == 5:
                    req["meshes"]["saliva"] = _mesh(hv)
        elif fno == 2:
            val = v if v < (1 << 63) else v - (1 << 64)
            req["high_frequency_index"] = val if val < (1 << 31) else val - (1 << 32)
        elif fno == 3:
            req["to_target_scale"] = struct.unpack("<f", v)[0]
        elif fno == 4:
            bind, coef = [], []
            for pf, pwt, pv in _fields(v):
                if pf == 1:
                    bind.append((pwt, pv))
                elif pf == 2:
                    coef.append((pwt, pv))
                elif pf == 3:
                    req["parameters"]["model_id"] = pv.decode("utf-8", "replace")
            req["parameters"]["bind_pose"] = _packed_floats(bind)
            req["parameters"]["solver_coefficients"] = _packed_floats(coef)
        elif fno == 5:
            names = {1: "rig_type", 2: "refinement_level", 3: "export_layers"}
            for qf, qwt, qv in _fields(v):
                if qf in names:
                    req["quality"][names[qf]] = qv
        elif fno == 6:
            for uf, uwt, uv in _fields(v):
                req["ue_version"]["major" if uf == 1 else "minor"] = uv
    req.setdefault("high_frequency_index", 0)  # proto3 default is omitted on the wire
    return req


def write_request_arrays(req, out_dir):
    """Writes the decoded auto-rig request as raw float32 files + autorig_request.json (metadata, no big arrays)."""
    meta = {k: v for k, v in req.items() if k not in ("meshes", "parameters")}
    meta["meshes"] = {}
    for name, verts in req["meshes"].items():
        flat = [c for v in verts for c in v]
        with open(os.path.join(out_dir, f"request_{name}.f32"), "wb") as f:
            f.write(struct.pack(f"<{len(flat)}f", *flat))
        meta["meshes"][name] = {"vertices": len(verts), "file": f"request_{name}.f32"}
    p = req.get("parameters", {})
    for key in ("bind_pose", "solver_coefficients"):
        vals = p.get(key, [])
        with open(os.path.join(out_dir, f"request_{key}.f32"), "wb") as f:
            f.write(struct.pack(f"<{len(vals)}f", *vals))
    meta["parameters"] = {"model_id": p.get("model_id"),
                          "bind_pose_floats": len(p.get("bind_pose", [])),
                          "solver_coefficients": len(p.get("solver_coefficients", []))}
    save_json(os.path.join(out_dir, "autorig_request.json"), meta)
    return meta


# ----------------------------------------------------------------------------------------------
# Auto-rig one edited character and collect the exact request + raw response.
# ----------------------------------------------------------------------------------------------

SAVED_DIR = os.path.join(PROJECT_DIR, "Saved")
AUTORIG_RAW = os.path.join(SAVED_DIR, "MetaHumanCharacterAutorig.dna")          # DNA exactly as returned by the cloud
AUTORIG_BODY = os.path.join(SAVED_DIR, "MetaHumanCharacterBody.dna")            # body DNA of the character (local)
AUTORIG_APPLIED = os.path.join(SAVED_DIR, "MetaHumanCharacterAutorigApplied.dna")  # after AlignFaceDNAWithBody


def rig_type_enum(name):
    """'JOINTS_AND_BLENDSHAPES' / 'JointsAndBlendShapes' / 'JOINTS_ONLY' -> unreal.MetaHumanRigType member
    (Python spells it JOINTS_AND_BLEND_SHAPES)."""
    want = name.replace("_", "").lower()
    for attr in dir(unreal.MetaHumanRigType):
        if attr.replace("_", "").lower() == want:
            return getattr(unreal.MetaHumanRigType, attr)
    raise ValueError(f"unknown rig type {name}")


def enable_capture_cvars():
    console("mh.Character.SaveAutoRiggedDNA 1")
    console("MetaHuman.Cloud.Autorig.SaveProtobuffers 1")
    console("MetaHuman.Cloud.Autorig.UseDdc 0")


def _pb_files():
    return {f: os.path.getmtime(os.path.join(PROJECT_DIR, f))
            for f in os.listdir(PROJECT_DIR) if f.endswith(".pb.bin")}


def move(src, dst):
    """Cross-drive safe move (Saved/ and the outputs may lie on two drives): copy to dst.part, rename, then delete src."""
    shutil.copyfile(src, dst + ".part")
    os.replace(dst + ".part", dst)
    os.remove(src)


def autorig(character, out_dir, progress, rig_type="JOINTS_AND_BLENDSHAPES", keep_applied=True, body_store=None):
    """Blocking auto-rig request; moves request/response artefacts into out_dir. Returns a result dict."""
    sub = subsystem()
    for p in (AUTORIG_RAW, AUTORIG_BODY, AUTORIG_APPLIED):
        if os.path.exists(p):
            os.remove(p)
    before = _pb_files()

    params = unreal.MetaHumanCharacterAutoRiggingRequestParams()
    params.blocking = True
    params.report_progress = False
    params.rig_type = rig_type_enum(rig_type)
    t0 = time.time()
    sub.request_auto_rigging(character, params)
    secs = time.time() - t0

    res = {"seconds": round(secs, 2), "rig_type": rig_type, "ok": os.path.exists(AUTORIG_RAW)}
    if not res["ok"]:
        return res
    os.makedirs(out_dir, exist_ok=True)
    move(AUTORIG_RAW, os.path.join(out_dir, "face.dna"))
    if os.path.exists(AUTORIG_APPLIED):
        if keep_applied:
            move(AUTORIG_APPLIED, os.path.join(out_dir, "face_applied.dna"))
        else:
            os.remove(AUTORIG_APPLIED)
    if os.path.exists(AUTORIG_BODY):
        if body_store:
            # training characters all share the default body: store each distinct body DNA once, by content hash
            h = sha256_file(AUTORIG_BODY)
            os.makedirs(body_store, exist_ok=True)
            dst = os.path.join(body_store, f"{h}.dna")
            if os.path.exists(dst):
                os.remove(AUTORIG_BODY)
            else:
                move(AUTORIG_BODY, dst)
            res["body_dna_shared"] = {"sha256": h, "file": dst}
        else:
            move(AUTORIG_BODY, os.path.join(out_dir, "body.dna"))

    new_pb = [f for f, m in _pb_files().items() if f not in before or m > before[f]]
    if new_pb:
        newest = max(new_pb, key=lambda f: os.path.getmtime(os.path.join(PROJECT_DIR, f)))
        dst = os.path.join(out_dir, "autorig_request.pb.bin")
        move(os.path.join(PROJECT_DIR, newest), dst)
        res["request_sha1"] = newest.split(".")[0]
        for f in new_pb:
            if f != newest and os.path.exists(os.path.join(PROJECT_DIR, f)):
                os.remove(os.path.join(PROJECT_DIR, f))
        with open(dst, "rb") as f:
            req = decode_autorig_request(f.read())
        res["request"] = write_request_arrays(req, out_dir)
    else:
        res["request"] = None
        progress("warn_no_protobuf_dump")

    for f in ("face.dna", "face_applied.dna", "body.dna", "autorig_request.pb.bin"):
        p = os.path.join(out_dir, f)
        if os.path.exists(p):
            res[f + "_bytes"] = os.path.getsize(p)
            res[f + "_sha256"] = sha256_file(p)
    for f in ("face.dna", "body.dna"):
        p = os.path.join(out_dir, f)
        if os.path.exists(p):
            res[f + "_info"] = json.loads(unreal.MwhBakeLibrary.describe_dna(p))
    return res


def run_main(name, main):
    """Wraps a bake main(progress) so that exceptions are logged and the commandlet always exits."""
    progress = Progress(name)
    progress("start", args=script_args(), pid=os.getpid())
    try:
        main(progress)
        progress("end")
    except Exception as e:  # noqa: BLE001 - log everything, the run is unattended
        progress("crash", error=repr(e), tb=traceback.format_exc())
        raise
