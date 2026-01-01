# Generates varied faces and auto-rigs each one (JOINTS_AND_BLENDSHAPES) to build
# (identity state -> calibrated cloud rig) training pairs for a local rig predictor.
#
# Per sample, <out>\<id>\ receives (see bake_preset_rigs.py for the file meanings):
#   face.dna (raw cloud response), face_applied.dna, body.dna,
#   autorig_request.pb.bin + request_*.f32 + autorig_request.json   (the EXACT input that was sent: conformed face/eyes/teeth/
#                                                                    cartilage/saliva/eyeshell/lashes/edge vertices, bind pose,
#                                                                    solver coefficients, model id, HF index, scale)
#   face_state.bin coefficients.f32 bind_pose.f32 state_vertices.f32 ...   (face editing state that produced the request)
#   generation.json           how the face was generated (mode, presets, weights, magnitude, HF variant, seeds)
#   meta.json, DONE.json
#
# Generation modes (per sample, chosen by --mode; "cycle" (default) = blend, randomize, blend_rand by sample index;
# "mix" draws one of all four at random):
#   blend      : FState::BlendPresets over k random presets with Dirichlet weights (whole face, symmetric, option Both)
#   randomize  : FState::Randomize(magnitude) from the archetype face
#   blend_rand : blend, then a small Randomize on top
#   coeff      : convex combination of k preset model coefficient vectors + Gaussian noise (pure Python path)
# FState::Randomize uses Titan's own RNG (not seedable from here): the resulting state is saved, which is what matters.
#
# Arguments (MWH_ARGS):
#   --start 0 --count 2 --seed 20261122 --mode cycle --k-min 2 --k-max 4
#   --mag-min 0.3 --mag-max 1.0 --hf random|keep|<int> --pause-min 5 --pause-max 10 --out <dir>
import argparse
import os
import random
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)) if "__file__" in globals() else os.path.join(os.environ.get("MWH_PROJECT_DIR", "."), "Scripts"))
import mwh_common as C  # noqa: E402

import json  # noqa: E402
import unreal  # noqa: E402

PKG = "/Game/MwhBake/Train"
MODES = ["blend", "randomize", "blend_rand", "coeff"]
_preset_coeff_cache = {}


def done_ok(out_dir, verify_hash=False):
    """Resume marker check: files listed in DONE.json exist with the recorded size (and hash with --verify-done)."""
    done = C.load_json(os.path.join(out_dir, "DONE.json"), None)
    if not done:
        return False
    for f, s in done.get("sha256", {}).items():
        p = os.path.join(out_dir, f)
        if not os.path.exists(p) or os.path.getsize(p) != done.get("bytes", {}).get(f, os.path.getsize(p)):
            return False
        if verify_hash and C.sha256_file(p) != s:
            return False
    return True


def dirichlet(rng, k):
    w = [rng.gammavariate(1.0, 1.0) for _ in range(k)]
    s = sum(w)
    return [x / s for x in w]


def preset_coefficients(name, coeff_cache_dir, progress):
    """Model coefficients of a preset (cached on disk; computing needs one add-to-edit, ~15 s)."""
    if name in _preset_coeff_cache:
        return _preset_coeff_cache[name]
    p = os.path.join(coeff_cache_dir, f"{name}.json")
    data = C.load_json(p, None)
    if data is None:
        sub = C.subsystem()
        ch = C.new_character(PKG, f"Coeff_{name}")
        try:
            if not sub.try_add_object_to_edit(ch):
                raise RuntimeError("try_add_object_to_edit failed")
            unreal.MwhBakeLibrary.initialize_from_preset(ch, C.load_preset(name))
            data = [float(x) for x in sub.get_face_model_coefficients(ch)]
        finally:
            if sub.is_object_added_for_editing(ch):
                sub.remove_object_to_edit(ch)
            C.delete_asset(ch)
        os.makedirs(coeff_cache_dir, exist_ok=True)
        C.save_json(p, data)
        progress("preset_coefficients_cached", preset=name, n=len(data))
    _preset_coeff_cache[name] = data
    return data


CYCLE = ["blend", "randomize", "blend_rand"]  # state-based modes (FState API), balanced by sample index


def generate(character, rng, a, presets_all, progress, idx):
    sub = C.subsystem()
    if a.mode == "mix":
        mode = rng.choice(MODES)
    elif a.mode == "cycle":
        mode = CYCLE[idx % len(CYCLE)]
    else:
        mode = a.mode
    gen = {"mode": mode}
    if mode in ("blend", "blend_rand", "coeff"):
        k = rng.randint(a.k_min, a.k_max)
        names = rng.sample(presets_all, k)
        weights = dirichlet(rng, k)
        gen.update({"presets": names, "weights": weights})
        if mode == "coeff":
            vecs = [preset_coefficients(n, a.coeff_cache, progress) for n in names]
            noise = rng.uniform(0.0, a.coeff_noise)
            mixed = [sum(w * v[j] for w, v in zip(weights, vecs)) for j in range(len(vecs[0]))]
            # model coefficients include fixed header-like entries; keep entries that are identical across presets
            fixed = [all(v[j] == vecs[0][j] for v in vecs) for j in range(len(vecs[0]))]
            mixed = [m if fx else m + rng.gauss(0.0, noise) for m, fx in zip(mixed, fixed)]
            gen["coeff_noise_sigma"] = noise
            sub.set_face_model_coefficients(character, mixed)
            sub.commit_face_state(character)
        else:
            objs = [C.load_preset(n) for n in names]
            if not unreal.MwhBakeLibrary.blend_face_presets(character, objs, weights, 2, -1, True):
                raise RuntimeError("blend_face_presets failed")
            if mode == "blend_rand":
                mag = rng.uniform(0.05, 0.3)
                gen["randomize_magnitude"] = mag
                unreal.MwhBakeLibrary.randomize_face(character, mag)
    elif mode == "randomize":
        mag = rng.uniform(a.mag_min, a.mag_max)
        gen["randomize_magnitude"] = mag
        unreal.MwhBakeLibrary.randomize_face(character, mag)

    if a.hf == "random":
        info = json.loads(unreal.MwhBakeLibrary.get_face_state_info(character))
        hf = rng.randrange(int(info["num_hf_variants"]))
        unreal.MwhBakeLibrary.set_face_high_frequency_variant(character, hf)
        gen["hf_variant"] = hf
    elif a.hf != "keep":
        unreal.MwhBakeLibrary.set_face_high_frequency_variant(character, int(a.hf))
        gen["hf_variant"] = int(a.hf)
    return gen


def bake_one(idx, a, presets_all, progress):
    sid = f"{idx:05d}"
    out = os.path.join(a.out, sid)
    os.makedirs(out, exist_ok=True)
    rng = random.Random(a.seed * 1000003 + idx)
    sub = C.subsystem()
    character = C.new_character(PKG, f"T_{sid}")
    meta = {"id": sid, "seed": a.seed, "index": idx}
    try:
        t0 = time.time()
        if not sub.try_add_object_to_edit(character):
            raise RuntimeError("try_add_object_to_edit failed")
        gen = generate(character, rng, a, presets_all, progress, idx)
        gen["generate_seconds"] = round(time.time() - t0, 2)
        C.save_json(os.path.join(out, "generation.json"), gen)
        meta["face_state"] = json.loads(unreal.MwhBakeLibrary.export_face_state(character, out))

        res = None
        for attempt in range(a.max_retries + 1):
            res = C.autorig(character, out, progress, a.rig_type, keep_applied=a.keep_applied,
                            body_store=os.path.join(a.out, "_body_dna"))
            progress("autorig", id=sid, attempt=attempt, ok=res["ok"], seconds=res["seconds"])
            if res["ok"]:
                break
            time.sleep(60 * (attempt + 1))
        meta["autorig"] = res
    finally:
        if sub.is_object_added_for_editing(character):
            sub.remove_object_to_edit(character)
        C.delete_asset(character)

    C.save_json(os.path.join(out, "meta.json"), meta)
    if not res or not res["ok"]:
        progress("sample_fail", id=sid)
        return False
    files = [f for f in os.listdir(out) if f != "DONE.json" and not f.endswith((".tmp", ".part"))]
    C.save_json(os.path.join(out, "DONE.json"), {"utc": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
                                                 "sha256": {f: C.sha256_file(os.path.join(out, f)) for f in files},
                                                 "bytes": {f: os.path.getsize(os.path.join(out, f)) for f in files}})
    progress("sample_ok", id=sid, mode=gen["mode"], autorig_seconds=res["seconds"], face_dna_bytes=res.get("face.dna_bytes"))
    return True


def main(progress):
    ap = argparse.ArgumentParser()
    ap.add_argument("--start", type=int, default=0)
    ap.add_argument("--count", type=int, default=2)
    ap.add_argument("--seed", type=int, default=20261122)
    ap.add_argument("--mode", default="cycle", choices=MODES + ["mix", "cycle"])
    ap.add_argument("--k-min", type=int, default=2)
    ap.add_argument("--k-max", type=int, default=4)
    ap.add_argument("--mag-min", type=float, default=0.3)
    ap.add_argument("--mag-max", type=float, default=1.0)
    ap.add_argument("--coeff-noise", type=float, default=0.05)
    ap.add_argument("--hf", default="random")
    ap.add_argument("--rig-type", default="JOINTS_AND_BLENDSHAPES")
    ap.add_argument("--pause-min", type=float, default=5.0)
    ap.add_argument("--pause-max", type=float, default=10.0)
    ap.add_argument("--max-retries", type=int, default=2)
    ap.add_argument("--verify-done", action="store_true", help="re-hash finished samples on resume (slow on the HDD)")
    ap.add_argument("--keep-applied", action="store_true",
                    help="also keep face_applied.dna (+45 MB/sample; it is derived locally from face.dna + body)")
    ap.add_argument("--out", default=os.path.join(C.CLOUD_ROOT, "rigs", "train"))
    ap.add_argument("--coeff-cache", default=os.path.join(C.CLOUD_ROOT, "rigs", "preset_coefficients"))
    a = ap.parse_args(C.script_args())

    presets_all = C.list_presets()
    progress("plan", start=a.start, count=a.count, mode=a.mode, presets=len(presets_all))
    C.enable_capture_cvars()
    if not C.cloud_login_ok(progress):
        progress("STOP_LOGIN_REQUIRED")
        return

    fails = 0
    for idx in range(a.start, a.start + a.count):
        if done_ok(os.path.join(a.out, f"{idx:05d}"), a.verify_done):
            progress("skip_done", id=idx)
            continue
        ok = bake_one(idx, a, presets_all, progress)
        unreal.SystemLibrary.collect_garbage()  # long unattended sessions: drop deleted characters/meshes
        fails = 0 if ok else fails + 1
        if fails >= 3:
            progress("STOP_TOO_MANY_FAILURES")
            return
        C.throttle(a.pause_min, a.pause_max)


C.run_main(os.environ.get("MWH_RUN_NAME", "train_rigs"), main)
