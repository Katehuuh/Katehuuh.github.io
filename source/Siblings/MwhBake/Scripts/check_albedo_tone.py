# Tone-independence check for the cloud face albedo.
# One character, HF index fixed, two different skin tones. For each tone the editor's own path is used
# (commit_skin_settings + request_texture_sources, blocking), then the maps the character STORES are exported.
# Expected: stored Basecolor differs between tones (re-synthesized locally with the tone), stored Normal is identical,
# and the raw download (DDC key = HF/map/resolution only, no tone) is the same input for both.
# Output: <cloud>\face\tone_check\tone{A,B}_{Basecolor,Normal}.png + tone_check.json
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)) if "__file__" in globals() else os.path.join(os.environ.get("MWH_PROJECT_DIR", "."), "Scripts"))
import mwh_common as C  # noqa: E402

import json  # noqa: E402
import unreal  # noqa: E402

TONES = {"A": (0.15, 0.25), "B": (0.85, 0.75)}


def main(progress):
    hf = int((C.script_args() or ["0"])[0])
    out = os.path.join(C.CLOUD_ROOT, "face", "tone_check")
    os.makedirs(out, exist_ok=True)
    if not C.cloud_login_ok(progress):
        progress("STOP_LOGIN_REQUIRED")
        return
    sub = C.subsystem()
    ch = C.new_character("/Game/MwhBake/Check", "ToneCheck")
    report = {"hf": hf, "tones": {}}
    try:
        if not sub.try_add_object_to_edit(ch):
            raise RuntimeError("try_add_object_to_edit failed")
        for tag, (u, v) in TONES.items():
            ss = ch.get_editor_property("skin_settings")
            sk = ss.get_editor_property("skin")
            sk.set_editor_property("u", u)
            sk.set_editor_property("v", v)
            sk.set_editor_property("face_texture_index", hf)
            ss.set_editor_property("skin", sk)
            sub.commit_skin_settings(ch, ss)
            params = unreal.MetaHumanCharacterTextureRequestParams()
            params.blocking = True
            params.report_progress = False
            t0 = time.time()
            sub.request_texture_sources(ch, params)
            secs = round(time.time() - t0, 2)
            info = {"u": u, "v": v, "request_seconds": secs, "has_hr": ch.get_editor_property("has_high_resolution_textures")}
            for m in ("Basecolor", "Normal"):
                p = os.path.join(out, f"tone{tag}_{m}.png")
                r = json.loads(unreal.MwhBakeLibrary.export_stored_face_texture(ch, C.FACE_MAPS.index(m), p))
                r["sha256"] = C.sha256_file(p) if r.get("ok") else None
                info[m] = r
            report["tones"][tag] = info
            progress("tone_done", tone=tag, **{k: v for k, v in info.items() if k not in ("Basecolor", "Normal")})
    finally:
        if sub.is_object_added_for_editing(ch):
            sub.remove_object_to_edit(ch)
        C.delete_asset(ch)
    a, b = report["tones"].get("A", {}), report["tones"].get("B", {})
    report["stored_basecolor_identical"] = a.get("Basecolor", {}).get("sha256") == b.get("Basecolor", {}).get("sha256")
    report["stored_normal_identical"] = a.get("Normal", {}).get("sha256") == b.get("Normal", {}).get("sha256")
    C.save_json(os.path.join(out, "tone_check.json"), report)
    progress("tone_check", basecolor_identical=report["stored_basecolor_identical"],
             normal_identical=report["stored_normal_identical"])


C.run_main(os.environ.get("MWH_RUN_NAME", "tone_check"), main)
