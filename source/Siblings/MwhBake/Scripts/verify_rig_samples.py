# Host-side check of baked rig samples (plain Python 3 + numpy, no Unreal).
#   python -I Scripts\verify_rig_samples.py <MWH_CLOUD>\rigs\presets
#   python -I Scripts\verify_rig_samples.py <MWH_CLOUD>\rigs\train
# For every sample folder with DONE.json: the request that was sent must equal the exported face state
# (solver coefficients == coefficients.f32, bind pose == bind_pose.f32) and face.dna must exist.
import hashlib
import json
import os
import sys

import numpy as np


def f32(p):
    return np.fromfile(p, dtype="<f4") if os.path.exists(p) else None


def main(root):
    rows, total = [], 0
    for name in sorted(os.listdir(root)):
        d = os.path.join(root, name)
        if not os.path.isdir(d) or name.startswith("_"):  # _body_dna = shared body DNA store
            continue
        done = os.path.exists(os.path.join(d, "DONE.json"))
        req = json.load(open(os.path.join(d, "autorig_request.json"))) if os.path.exists(os.path.join(d, "autorig_request.json")) else {}
        c_req, c_state = f32(os.path.join(d, "request_solver_coefficients.f32")), f32(os.path.join(d, "coefficients.f32"))
        b_req, b_state = f32(os.path.join(d, "request_bind_pose.f32")), f32(os.path.join(d, "bind_pose.f32"))
        face = f32(os.path.join(d, "request_face.f32"))
        size = sum(os.path.getsize(os.path.join(d, f)) for f in os.listdir(d))
        total += size
        rows.append({
            "sample": name, "done": done, "MB": round(size / 1e6, 1),
            "face_dna_MB": round(os.path.getsize(os.path.join(d, "face.dna")) / 1e6, 1) if os.path.exists(os.path.join(d, "face.dna")) else None,
            "hf_index": req.get("high_frequency_index"), "scale": req.get("to_target_scale"),
            "quality": req.get("quality"), "model_id": (req.get("parameters") or {}).get("model_id"),
            "request_face_vertices": None if face is None else len(face) // 3,
            "coefficients": None if c_req is None else len(c_req),
            "coeff_request_equals_state": None if c_req is None or c_state is None else bool(np.array_equal(c_req, c_state)),
            "bind_pose": None if b_req is None else len(b_req),
            "bind_request_equals_state": None if b_req is None or b_state is None else bool(np.array_equal(b_req, b_state)),
            "meshes": {k: v["vertices"] for k, v in (req.get("meshes") or {}).items()},
        })
    print(json.dumps({"samples": rows, "total_MB": round(total / 1e6, 1)}, indent=1))


if __name__ == "__main__":
    main(sys.argv[1])
