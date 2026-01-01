# Cloud auto-rig harvest for the local MetaWebHuman face rig predictor (JOINTS_ONLY, refinement NONE).
#
# RUNS ON THE MwhRigLab PROJECT (needs unreal.MwhRigLabLibrary: AutorigRaw / DumpAutorigInputs / ExportDnaArrays), never in
# MwhBake. Launch (hidden, muted, resumable; the watchdog relaunches after a crash):
#   Start-Process powershell -WindowStyle Hidden -ArgumentList '-NoProfile -ExecutionPolicy Bypass -File <MwhRigLab>\Scripts\run_riglab_until_done.ps1 -Script <MwhBake>\Scripts\bake_rig_harvest.py -Name rig_harvest -ScriptArgs "--phases P,R,H,V1,V2,V3 --random 600"'
#
# What the rig-lab tests established (see MwhRigLab: Scripts/riglab_tests.py):
#   * the cloud joint behaviour (DNA joint-group values) and RBF pose joint outputs depend ONLY on the 1198 PCA weights of
#     the serialized patch state, on the HF index and on to_target_scale; NOT on the rigid patch params, sculpt deltas,
#     request vertices, bind pose or body (T1 vs B1: rotations bit-identical).
#   * affine in the PCA weights (MID == (B1+B2)/2 to 8.5e-5), translations exactly proportional to to_target_scale,
#     HF index = an additive per-index offset (independent of the PCA weights), deterministic, ~4 s per call.
#   * meshes, neutral joints, skin weights, PSD/GUI/animated-map data are local (FState::StateToDna reproduces them).
# So per sample we only need: PCA weights in, joint-group values + RBF pose outputs out.
#
# Phases (sample id = <phase><k:04d>, deterministic from --seed; every sample: rigid params = the archetype's
# (scale 1, rotation identity, translation = patch centre of gravity), no sculpt deltas, request exactly as
# FMetaHumanCharacterEditorCloudRequests::InitFaceAutoRigParams builds it for that state (to_target_scale = the state's
# global scale), then the HF index of the plan):
#   P   23  probe: k=0 archetype (all PCA 0, HF -1); k=1..22: only region k-1 random (finds which DNA entries each region drives)
#   R   N   random PCA weights (mixture: prior Gaussian, preset blends, per-region preset shuffles, Epic-like uniform), HF -1
#   H   153 PCA 0, HF k (the additive HF offset table: d_h = y(H_h) - y(P_0))
#   V1  40  held out: random PCA (other seed), HF -1
#   V2  29  held out: every preset exactly as the editor sends it (real rigid params, sculpt deltas, HF and scale)
#   V3  30  held out: random PCA + random HF + to_target_scale x U(0.9, 1.15) (additivity and scale law together)
#
# Per sample, <out>\samples\<id>\: request\ (request_solver_coefficients.f32, request_bind_pose.f32, request_params.json;
# with --keep-request-arrays also the request_<mesh>.f32 vertex files), autorig_request.pb.bin (the EXACT request bytes:
# vertices, bind pose, state vector, HF, scale, quality), face.dna (the cloud DNA as returned), arrays\ (ExportDnaArrays with
# RBF: jg_values.f32 etc.), meta.json, DONE.json (written last = resume marker).
#
# Arguments (MWH_ARGS): --phases P,R,H,V1,V2,V3 --random 600 --seed 20261122 --out <dir> --pause-min 10 --pause-max 15
#   --max-retries 4 --backoff 60 --limit 0 (max samples this run, 0 = all) --only <id,id> --dry-run --keep-request-arrays
#   --no-dna (do not keep face.dna; arrays + pb only)
import argparse
import json
import math
import os
import random
import shutil
import sys
import time

sys.path.insert(0, os.path.join(os.environ.get("MWH_PROJECT_DIR", "."), "Scripts"))   # runs in the MwhRigLab project (riglab_common)
import riglab_common as C  # noqa: E402

import unreal  # noqa: E402

DEFAULT_OUT = os.path.join(C.ROOT, "harvest")
NUM_HF = 153
MESH_FILES = ["face", "teeth", "saliva", "eye_left", "eye_right", "eye_shell", "eye_lashes", "eye_edge", "cartilage"]


# ---------------------------------------------------------------- serialized patch state (1397 floats) helpers
def split_state(coeffs):
    n = int(round(coeffs[0]))
    i, patches = 1, []
    for _ in range(n):
        m = int(round(coeffs[i + 8]))
        patches.append([coeffs[i], list(coeffs[i + 1:i + 5]), list(coeffs[i + 5:i + 8]), list(coeffs[i + 9:i + 9 + m])])
        i += 9 + m
    assert i == len(coeffs)
    return patches


def join_state(patches):
    out = [float(len(patches))]
    for s, q, t, w in patches:
        out += [float(s)] + [float(x) for x in q] + [float(x) for x in t] + [float(len(w))] + [float(x) for x in w]
    return out


def state_with_weights(archetype, region_weights):
    """Archetype rigid params + the given per-region PCA weights."""
    patches = split_state(archetype)
    for p, w in zip(patches, region_weights):
        assert len(w) == len(p[3])
        p[3] = list(w)
    return join_state(patches)


# ---------------------------------------------------------------- setup: archetype + preset statistics (cached)
def setup(a, progress):
    d = os.path.join(a.out, "setup")
    path = os.path.join(d, "setup.json")
    data = C.load_json(path)
    if data:
        return data
    os.makedirs(d, exist_ok=True)
    presets = {}
    with C.EditedCharacter("RH_Setup") as ch:
        C.L.reset_face(ch)
        archetype = [float(x) for x in C.subsystem().get_face_model_coefficients(ch)]
        for name in C.list_presets():
            if not C.L.initialize_from_preset(ch, C.load_preset(name)):
                raise RuntimeError(f"initialize_from_preset {name} failed")
            presets[name] = [float(x) for x in C.subsystem().get_face_model_coefficients(ch)]
    sizes = [len(p[3]) for p in split_state(archetype)]
    # per-mode mean / std over the presets (PCA weights only)
    pw = {n: [w for p in split_state(v) for w in p[3]] for n, v in presets.items()}
    dim = sum(sizes)
    mean = [sum(v[k] for v in pw.values()) / len(pw) for k in range(dim)]
    std = [math.sqrt(sum((v[k] - mean[k]) ** 2 for v in pw.values()) / max(1, len(pw) - 1)) for k in range(dim)]
    data = {"archetype": archetype, "region_sizes": sizes, "presets": presets, "pca_mean": mean, "pca_std": std,
            "created": time.strftime("%Y-%m-%dT%H:%M:%S")}
    C.save_json(path, data)
    progress("setup_done", presets=len(presets), dim=dim, region_sizes=sizes,
             std_min=min(std), std_median=sorted(std)[dim // 2], std_max=max(std))
    return data


# ---------------------------------------------------------------- sampling (pure Python, deterministic per sample id)
class Sampler:
    def __init__(self, setup_data):
        self.arch = setup_data["archetype"]
        self.sizes = setup_data["region_sizes"]
        self.presets = setup_data["presets"]
        self.names = sorted(self.presets)
        self.preset_w = {n: [p[3] for p in split_state(v)] for n, v in self.presets.items()}
        std = setup_data["pca_std"]
        # per-mode prior scale: preset spread, floored at 0.15 (Epic's Randomize draws U(-m, m), m <= 1, std <= 0.58)
        self.sigma, k = [], 0
        for s in self.sizes:
            self.sigma.append([max(std[k + i], 0.15) for i in range(s)])
            k += s

    def zeros(self):
        return [[0.0] * s for s in self.sizes]

    def gaussian(self, rng, kappa):
        return [[rng.gauss(0.0, kappa * sg) for sg in reg] for reg in self.sigma]

    def add(self, x, y, wy=1.0):
        return [[p + wy * q for p, q in zip(rx, ry)] for rx, ry in zip(x, y)]

    def preset_blend(self, rng):
        k = rng.randint(2, 4)
        names = rng.sample(self.names, k)
        g = [rng.gammavariate(1.0, 1.0) for _ in names]
        s = sum(g)
        out = self.zeros()
        for n, gi in zip(names, g):
            out = self.add(out, self.preset_w[n], gi / s)
        return out, {"presets": names, "weights": [gi / s for gi in g]}

    def region_shuffle(self, rng):
        picks = [rng.choice(self.names) for _ in self.sizes]
        gains = [rng.uniform(0.8, 1.2) for _ in self.sizes]
        out = [[gn * w for w in self.preset_w[n][r]] for r, (n, gn) in enumerate(zip(picks, gains))]
        return out, {"region_presets": picks, "gains": gains}

    def random(self, rng, k):
        kind = ("gauss", "gauss", "gauss", "gauss", "blend", "blend", "blend", "shuffle", "shuffle", "uniform")[k % 10]
        info = {"kind": kind}
        if kind == "gauss":
            kappa = rng.uniform(0.4, 1.1)  # x preset spread per mode: |w| ~ 10..25 (presets ~ 8..15, Epic Randomize(1) ~ 20)
            w = self.gaussian(rng, kappa)
            info["kappa"] = kappa
        elif kind == "blend":
            w, extra = self.preset_blend(rng)
            w = self.add(w, self.gaussian(rng, 0.4))
            info.update(extra)
        elif kind == "shuffle":
            w, extra = self.region_shuffle(rng)
            w = self.add(w, self.gaussian(rng, 0.3))
            info.update(extra)
        else:
            m = rng.uniform(0.3, 1.0)
            w = [[rng.uniform(-m, m) for _ in range(s)] for s in self.sizes]
            info["magnitude"] = m
        return w, info


def plan(a, sampler):
    """Ordered list of (sample id, phase, k). Content is generated lazily from (seed, id)."""
    counts = {"P": 1 + len(sampler.sizes), "R": a.random, "H": NUM_HF, "V1": 40, "V2": len(sampler.names), "V3": 30}
    out = []
    for ph in a.phases.split(","):
        ph = ph.strip()
        out += [(f"{ph}{k:04d}", ph, k) for k in range(counts[ph])]
    return out


def make_sample(sid, ph, k, a, sampler):
    """-> dict(kind=state|preset, coeffs or preset, hf, scale_factor, info)"""
    rng = random.Random(f"{a.seed}:{sid}")
    if ph == "P":
        w = sampler.zeros()
        info = {"probe_region": None}
        if k > 0:
            r = k - 1
            w[r] = [rng.gauss(0.0, sg) for sg in sampler.sigma[r]]
            info["probe_region"] = r
        return {"kind": "state", "weights": w, "hf": -1, "scale_factor": 1.0, "info": info}
    if ph == "R":
        w, info = sampler.random(rng, k)
        return {"kind": "state", "weights": w, "hf": -1, "scale_factor": 1.0, "info": info}
    if ph == "H":
        return {"kind": "state", "weights": sampler.zeros(), "hf": k, "scale_factor": 1.0, "info": {}}
    if ph == "V1":
        w, info = sampler.random(random.Random(f"{a.seed + 7777}:{sid}"), k)
        return {"kind": "state", "weights": w, "hf": -1, "scale_factor": 1.0, "info": info}
    if ph == "V2":
        return {"kind": "preset", "preset": sampler.names[k], "hf": None, "scale_factor": 1.0, "info": {}}
    if ph == "V3":
        w, info = sampler.random(rng, k + 3)
        return {"kind": "state", "weights": w, "hf": rng.randrange(NUM_HF), "scale_factor": rng.uniform(0.9, 1.15), "info": info}
    raise ValueError(ph)


# ---------------------------------------------------------------- one sample
def done_ok(d):
    done = C.load_json(os.path.join(d, "DONE.json"))
    if not done:
        return False
    return all(os.path.exists(os.path.join(d, f)) and os.path.getsize(os.path.join(d, f)) == n
               for f, n in done.get("bytes", {}).items())


def set_params(request_dir, **kw):
    p = C.load_json(os.path.join(request_dir, "request_params.json"))
    p.update(kw)
    C.save_json(os.path.join(request_dir, "request_params.json"), p)
    return p


def build_request(sample, d, ch_state, ch_preset, sampler, progress):
    req = os.path.join(d, "request")
    if os.path.exists(req):
        shutil.rmtree(req)
    if sample["kind"] == "preset":
        if not C.L.initialize_from_preset(ch_preset, C.load_preset(sample["preset"])):
            raise RuntimeError(f"initialize_from_preset {sample['preset']} failed")
        res = json.loads(C.L.dump_autorig_inputs(ch_preset, req))
        params = C.load_json(os.path.join(req, "request_params.json"))
    else:
        coeffs = state_with_weights(sampler.arch, sample["weights"])
        if not C.L.reset_face(ch_state) or not C.L.set_face_coefficients(ch_state, coeffs):
            raise RuntimeError("could not set the face state")
        res = json.loads(C.L.dump_autorig_inputs(ch_state, req))
        params = C.load_json(os.path.join(req, "request_params.json"))
        params = set_params(req, high_frequency_index=int(sample["hf"]),
                            to_target_scale=float(params["to_target_scale"]) * float(sample["scale_factor"]))
    if not res.get("ok"):
        raise RuntimeError(f"dump_autorig_inputs failed: {res}")
    return req, params


def harvest_one(sid, ph, k, a, sampler, ch_state, ch_preset, progress):
    d = os.path.join(a.out, "samples", sid)
    os.makedirs(d, exist_ok=True)
    sample = make_sample(sid, ph, k, a, sampler)
    t0 = time.time()
    req, params = build_request(sample, d, ch_state, ch_preset, sampler, progress)
    meta = {"id": sid, "phase": ph, "k": k, "seed": a.seed, "kind": sample["kind"], "hf": params["high_frequency_index"],
            "to_target_scale": params["to_target_scale"], "scale_factor": sample["scale_factor"],
            "preset": sample.get("preset"), "info": sample["info"], "prepare_seconds": round(time.time() - t0, 2)}
    if a.dry_run:
        C.save_json(os.path.join(d, "meta.json"), meta)
        progress("dry_run_sample", id=sid, hf=meta["hf"], scale=meta["to_target_scale"], kind=sample["kind"])
        return "dry"

    res = None
    for attempt in range(a.max_retries + 1):
        res = C.send_request(req, d, progress, "JOINTS_ONLY", "NONE")
        if res.get("ok"):
            break
        progress("send_fail", id=sid, attempt=attempt, error=res.get("error"))
        if res.get("error") in C.FATAL_ERRORS:
            return "fatal:" + str(res.get("error"))
        C.throttle(a.backoff * (2 ** attempt), a.backoff * (2 ** attempt) * 1.2, progress)
    meta["autorig"] = {k2: v for k2, v in res.items() if k2 != "request_meta"}
    meta["request_meta"] = res.get("request_meta")
    if not res.get("ok"):
        C.save_json(os.path.join(d, "meta.json"), meta)
        return "fail"

    exp = json.loads(C.L.export_dna_arrays(os.path.join(d, "face.dna"), os.path.join(d, "arrays"), 8))
    meta["arrays"] = exp
    if not exp.get("ok"):
        C.save_json(os.path.join(d, "meta.json"), meta)
        return "fail"
    # the protobuf keeps the exact vertices: drop the bulky decoded copies unless asked to keep them
    if not a.keep_request_arrays:
        for m in MESH_FILES:
            p = os.path.join(req, f"request_{m}.f32")
            if os.path.exists(p):
                os.remove(p)
    sv = os.path.join(req, "state_vertices.f32")
    if os.path.exists(sv):
        os.remove(sv)
    if a.no_dna:
        os.remove(os.path.join(d, "face.dna"))
    C.save_json(os.path.join(d, "meta.json"), meta)
    files = []
    for root, _, names in os.walk(d):
        for n in names:
            if n != "DONE.json" and not n.endswith((".tmp", ".part")):
                files.append(os.path.relpath(os.path.join(root, n), d))
    C.save_json(os.path.join(d, "DONE.json"), {
        "utc": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
        "bytes": {f: os.path.getsize(os.path.join(d, f)) for f in files},
        "sha256": {f: C.MC.sha256_file(os.path.join(d, f)) for f in ("face.dna", "autorig_request.pb.bin") if f in files}})
    progress("sample_ok", id=sid, phase=ph, hf=meta["hf"], seconds=res.get("seconds"))
    return "ok"


def main(progress):
    ap = argparse.ArgumentParser()
    ap.add_argument("--phases", default="P,R,H,V1,V2,V3")
    ap.add_argument("--random", type=int, default=600)
    ap.add_argument("--seed", type=int, default=20261122)
    ap.add_argument("--out", default=DEFAULT_OUT)
    ap.add_argument("--pause-min", type=float, default=10.0)
    ap.add_argument("--pause-max", type=float, default=15.0)
    ap.add_argument("--max-retries", type=int, default=4)
    ap.add_argument("--backoff", type=float, default=60.0)
    ap.add_argument("--limit", type=int, default=0)
    ap.add_argument("--only", default="")
    ap.add_argument("--dry-run", action="store_true")
    ap.add_argument("--keep-request-arrays", action="store_true")
    ap.add_argument("--no-dna", action="store_true")
    a = ap.parse_args(C.script_args())
    a.out = os.path.normpath(a.out)
    os.makedirs(a.out, exist_ok=True)

    C.enable_capture_cvars()
    if not a.dry_run and not C.cloud_login_ok(progress):
        progress("STOP_LOGIN_REQUIRED")
        return
    sampler = Sampler(setup(a, progress))
    todo = plan(a, sampler)
    if a.only:
        keep = set(x.strip() for x in a.only.split(","))
        todo = [t for t in todo if t[0] in keep]
    C.save_json(os.path.join(a.out, "plan.json"), {"args": vars(a), "samples": [t[0] for t in todo]})
    progress("plan", samples=len(todo), phases=a.phases, random=a.random)

    done = fails = 0
    with C.EditedCharacter("RH_State") as ch_state, C.EditedCharacter("RH_Preset") as ch_preset:
        for n, (sid, ph, k) in enumerate(todo):
            d = os.path.join(a.out, "samples", sid)
            if done_ok(d):
                continue
            if a.limit and done >= a.limit:
                progress("limit_reached", limit=a.limit)
                break
            if done and done % 200 == 0 and not a.dry_run and not C.cloud_login_ok(progress):
                progress("STOP_LOGIN_REQUIRED")
                return
            r = harvest_one(sid, ph, k, a, sampler, ch_state, ch_preset, progress)
            if r.startswith("fatal"):
                progress("STOP_FATAL", error=r)
                return
            done += 1
            fails = 0 if r in ("ok", "dry") else fails + 1
            if fails >= 5:
                progress("STOP_TOO_MANY_FAILURES")
                return
            if done % 50 == 0:
                unreal.SystemLibrary.collect_garbage()
            if not a.dry_run:
                C.throttle(a.pause_min, a.pause_max)
    progress("harvest_pass_done", processed=done)


C.run_main(os.environ.get("MWH_RUN_NAME", "rig_harvest"), main)
