# Fits the local face-rig predictor from a bake_rig_harvest.py harvest (numpy; run with a Python that has numpy).
#
#   y(b, h, s) = S_s( a + sum_r G_r b_r + d_h )      b = 1198 PCA weights (22 regions), h = HF index (-1 = none), s = to_target_scale
#   y = every LOD0 joint-group value of the cloud DNA (P0000 layout order, 1,000,930 values). RBF pose joint outputs are
#       derived from the joint groups by the DNA reader, so they need no model.
#   S_s multiplies translation attributes (attr 0..2) by s; G_r is nonzero only on the entries region r drives (probe phase).
#
# Steps (default all):  load -> coverage -> fit -> hf -> validate -> export
#   python fit_rig_model.py --harvest <MWH_CLOUD>\riglab\harvest --work <a work folder>
#          --out <MWH_CLOUD>\riglab\model
# Memory: Y is kept as a float32 memmap on the SSD work dir (samples x entries, ~4.3 MB per sample).
import argparse
import json
import os
import sys
import time

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import riglab_db as R  # noqa: E402

TRAIN_PHASES = ("P", "R")
PRUNE = 1e-4          # the cloud zeroes |values| below ~1e-4 (observed: MID-avg <= 8.5e-5, pruned values <= 1.7e-4)
TOL_PROBE = 1e-5      # an entry depends on region r if probe r moves it by more than this (after scale normalisation)
HELD_OUT = ("V1", "V2", "V3")
NUM_HF = 153
VARIANTS = ("f32", "f16h32", "f16", "i8")   # coefficient precision (+ HF table precision: f32 for f32/f16h32, f16 otherwise)


def log(*a):
    print(time.strftime("%H:%M:%S"), *a, flush=True)


# ------------------------------------------------------------------------------------------------ load
def list_samples(harvest):
    out = []
    root = os.path.join(harvest, "samples")
    for sid in sorted(os.listdir(root)):
        d = os.path.join(root, sid)
        if os.path.exists(os.path.join(d, "DONE.json")):
            meta = json.load(open(os.path.join(d, "meta.json")))
            out.append((sid, d, meta))
    return out


def layout_of(arrays_dir):
    """Entry layout of jg_values: output row (joint*9+attr) and input column per value; RBF keys."""
    d = R.DnaArrays(arrays_dir)
    ins, outs = d.arr("jg_inputs.u16", np.uint16), d.arr("jg_outputs.u16", np.uint16)
    rows, cols = [], []
    for g in d.info["joint_groups"]:
        gi = ins[g["off_in"]:g["off_in"] + g["n_in"]].astype(np.int64)
        go = outs[g["off_out"]:g["off_out"] + g["n_out"]].astype(np.int64)
        rr, cc = np.meshgrid(go, gi, indexing="ij")
        rows.append(rr.ravel()); cols.append(cc.ravel())
    return np.concatenate(rows), np.concatenate(cols), d


def rbf_dict(d):
    cnt = d.arr("rbf_pose_counts.u32", np.uint32).reshape(-1, 2)
    outi = d.arr("rbf_pose_out.u16", np.uint16).astype(np.int64)
    vals = d.arr("rbf_pose_val.f32", np.float32)
    keys, v, o = [], [], 0
    for p, (no, nv) in enumerate(cnt):
        keys += [(p, int(x)) for x in outi[o:o + no]]
        v.append(vals[o:o + no])
        o += no
    return dict(zip(keys, np.concatenate(v)))


def step_load(a):
    samples = list_samples(a.harvest)
    log("samples with DONE:", len(samples))
    ref_dir = next(d for sid, d, m in samples if sid == "P0000")   # reference layout = the archetype rig
    rows, cols, d0 = layout_of(os.path.join(ref_dir, "arrays"))
    ref_in = d0.arr("jg_inputs.u16", np.uint16)
    # RBF pose joint outputs are NOT stored data: the DNA reader derives them from the joint groups
    # (RigLogicLib dna/DenormalizedData.h populateRBFPoseJointOutputValues), so only the joint groups are modelled.
    rbf_keys = set()
    if a.with_rbf:
        for sid, d, meta in samples:
            rbf_keys |= set(rbf_dict(R.DnaArrays(os.path.join(d, "arrays"))).keys())
    rbf_keys = sorted(rbf_keys)
    n_jg = len(rows)
    n = n_jg + len(rbf_keys)
    attr = np.concatenate([rows % 9, np.array([k[1] % 9 for k in rbf_keys], np.int64)])
    os.makedirs(a.work, exist_ok=True)
    Y = np.lib.format.open_memmap(os.path.join(a.work, "Y.npy"), mode="w+", dtype=np.float32, shape=(len(samples), n))
    B = np.zeros((len(samples), 1198), np.float64)
    info = []
    key_index = {k: i for i, k in enumerate(rbf_keys)}
    ref_out = d0.arr("jg_outputs.u16", np.uint16)
    ref_pos = None
    remapped = []
    for i, (sid, d, meta) in enumerate(samples):
        arr = R.DnaArrays(os.path.join(d, "arrays"))
        y = np.zeros(n, np.float32)
        vals = arr.arr("jg_values.f32", np.float32)
        if (len(vals) == n_jg and np.array_equal(arr.arr("jg_inputs.u16", np.uint16), ref_in)
                and np.array_equal(arr.arr("jg_outputs.u16", np.uint16), ref_out)):
            y[:n_jg] = vals
        else:
            # the cloud drops joint-group rows whose values were all pruned to 0: scatter into the reference layout
            if ref_pos is None:
                ref_pos = {(int(r_), int(c_)): k for k, (r_, c_) in enumerate(zip(rows, cols))}
            r2, c2, _ = layout_of(os.path.join(d, "arrays"))
            for v, r_, c_ in zip(vals, r2, c2):
                y[ref_pos[(int(r_), int(c_))]] = v
            remapped.append(sid)
        if a.with_rbf:
            for k, v in rbf_dict(arr).items():
                y[n_jg + key_index[k]] = v
        s = float(meta["to_target_scale"])
        y[attr < 3] /= s                      # canonical scale
        Y[i] = y
        coef = np.fromfile(os.path.join(d, "request", "request_solver_coefficients.f32"), np.float32)
        B[i] = R.pca_weights_from_state(coef)[0]
        info.append({"id": sid, "phase": meta["phase"], "k": meta["k"], "hf": meta["hf"], "s": s})
    Y.flush()
    np.save(os.path.join(a.work, "B.npy"), B)
    np.save(os.path.join(a.work, "attr.npy"), attr)
    json.dump({"samples": info, "n_jg": n_jg, "rbf_keys": rbf_keys, "rows": None}, open(os.path.join(a.work, "index.json"), "w"))
    np.save(os.path.join(a.work, "jg_rows.npy"), rows)
    np.save(os.path.join(a.work, "jg_cols.npy"), cols)
    log("Y", Y.shape, "B", B.shape, "samples remapped to the P0000 layout:", remapped)


def open_work(a):
    Y = np.load(os.path.join(a.work, "Y.npy"), mmap_mode="r")
    B = np.load(os.path.join(a.work, "B.npy"))
    attr = np.load(os.path.join(a.work, "attr.npy"))
    idx = json.load(open(os.path.join(a.work, "index.json")))
    return Y, B, attr, idx


# ------------------------------------------------------------------------------------------------ helpers
def region_layout():
    db = R.Database()
    n_r = np.array([r["range"][1] - r["range"][0] for r in db.neutral.regions])
    cols_r = [np.arange(*r["range"]) for r in db.neutral.regions]
    return n_r, cols_r, db.neutral.region_names()


def bits(c):
    return [r for r in range(22) if (int(c) >> r) & 1]


def k_of(cov, n_r):
    k = np.zeros(len(cov), np.int64)
    for r in range(22):
        k += ((cov >> np.uint32(r)) & np.uint32(1)).astype(np.int64) * int(n_r[r])
    return k


# ------------------------------------------------------------------------------------------------ coverage
def step_coverage(a):
    Y, B, attr, idx = open_work(a)
    S = idx["samples"]
    n = idx["n_jg"]
    pid = {s["k"]: i for i, s in enumerate(S) if s["phase"] == "P"}
    assert 0 in pid and len(pid) == 23, "probe phase incomplete"
    y0 = np.asarray(Y[pid[0], :n], np.float64)
    cov = np.zeros(n, np.uint32)
    for r in range(22):
        moved = np.abs(np.asarray(Y[pid[r + 1], :n], np.float64) - y0) > TOL_PROBE
        cov |= (moved.astype(np.uint32) << np.uint32(r))
    rows = np.load(os.path.join(a.work, "jg_rows.npy"))
    joint = rows // 9
    jcov = np.zeros(joint.max() + 1, np.uint32)
    np.bitwise_or.at(jcov, joint, cov)
    cov_joint = jcov[joint]
    np.save(os.path.join(a.work, "coverage_entry.npy"), cov)
    np.save(os.path.join(a.work, "coverage.npy"), cov_joint)
    n_r, _, names = region_layout()
    n_train = sum(1 for s in S if s["phase"] in TRAIN_PHASES)
    rep = {"n_train": n_train}
    for label, cv in (("entry", cov), ("joint", cov_joint)):
        k = k_of(cv, n_r)
        nreg = np.array([bin(int(c)).count("1") for c in cv]) if label == "entry" else None
        rep[label] = {"signatures": int(len(np.unique(cv))), "entries_no_region": int((cv == 0).sum()),
                      "inputs_p50": float(np.percentile(k, 50)), "inputs_p90": float(np.percentile(k, 90)),
                      "inputs_p99": float(np.percentile(k, 99)), "inputs_max": int(k.max()),
                      "coefficients": int(k.sum()), "needs_samples": int(k.max()) + 1}
        if nreg is not None:
            rep[label]["regions_max"] = int(nreg.max())
            rep[label]["regions_mean_nonzero"] = float(nreg[nreg > 0].mean())
        log(f"coverage ({label} level): {rep[label]}")
    rep["entries_per_region"] = {names[r]: int(((cov_joint >> np.uint32(r)) & np.uint32(1)).sum()) for r in range(22)}
    json.dump(rep, open(os.path.join(a.work, "coverage.json"), "w"), indent=1)
    ok = rep["joint"]["needs_samples"] <= n_train - 20
    log(f"training samples {n_train}: {'enough' if ok else 'NOT enough'} for the joint-level coverage "
        f"(needs {rep['joint']['needs_samples']} + margin)")


# ------------------------------------------------------------------------------------------------ fit
def step_fit(a):
    from scipy.linalg import solve_triangular
    Y, B, attr, idx = open_work(a)
    S = idx["samples"]
    n = idx["n_jg"]
    cov = np.load(os.path.join(a.work, "coverage.npy"))[:n]
    train = np.array([i for i, s in enumerate(S) if s["phase"] in TRAIN_PHASES])
    assert all(S[i]["hf"] == -1 for i in train)
    log("loading", len(train), "training rows")
    Ytr = np.empty((len(train), n), np.float32)
    for j, i in enumerate(train):
        Ytr[j] = Y[i, :n]
    Btr = B[train]
    n_r, cols_r, _ = region_layout()
    sigs = np.unique(cov)
    sizes = [(int(c), int((cov == c).sum()), int(sum(n_r[r] for r in bits(c)))) for c in sigs]
    total = sum(m * k for _, m, k in sizes)
    log(f"{len(sigs)} signatures, {total:,} coefficients")
    coef = np.lib.format.open_memmap(os.path.join(a.work, "coef_f32.npy"), mode="w+", dtype=np.float32, shape=(total,))
    entries = np.empty(n, np.int64)
    intercept = np.zeros(n, np.float64)
    resid = np.zeros(n, np.float32)
    blocks = []
    off_c = off_e = 0
    for c, m, k in sizes:
        ent = np.nonzero(cov == c)[0]
        regs = bits(c)
        bcols = np.concatenate([cols_r[r] for r in regs]) if regs else np.zeros(0, np.int64)
        X = np.concatenate([np.ones((len(train), 1)), Btr[:, bcols]], axis=1)
        if X.shape[0] < X.shape[1] + 10:
            raise RuntimeError(f"signature {c:#x}: {X.shape[1]} unknowns, {X.shape[0]} samples")
        Q, Rm = np.linalg.qr(X)
        sv = np.linalg.svd(Rm, compute_uv=False)
        for s0 in range(0, m, 20000):
            e = ent[s0:s0 + 20000]
            Yc = Ytr[:, e].astype(np.float64)
            Wc = solve_triangular(Rm, Q.T @ Yc)
            resid[e] = np.abs(Yc - X @ Wc).max(0)
            intercept[e] = Wc[0]
            coef[off_c + s0 * k: off_c + (s0 + len(e)) * k] = Wc[1:].T.astype(np.float32).ravel()   # entry-major (m x k)
        entries[off_e:off_e + m] = ent
        blocks.append({"signature": c, "regions": regs, "k": k, "m": m, "coef_offset": off_c, "entry_offset": off_e,
                       "cond": float(sv[0] / sv[-1])})
        off_c += m * k
        off_e += m
    coef.flush()
    np.save(os.path.join(a.work, "intercept.npy"), intercept)
    np.save(os.path.join(a.work, "entries.npy"), entries)
    np.save(os.path.join(a.work, "train_resid_max.npy"), resid)
    json.dump(blocks, open(os.path.join(a.work, "blocks.json"), "w"))
    t = attr[:n] < 3
    r_ = (attr[:n] >= 3) & (attr[:n] < 6)
    log(f"fit done: training residual (canonical units) translation max {resid[t].max():.3e} p99.9 {np.percentile(resid[t], 99.9):.3e} | "
        f"rotation max {resid[r_].max():.3e} p99.9 {np.percentile(resid[r_], 99.9):.3e} | worst block cond {max(b['cond'] for b in blocks):.3e}")


class Model:
    def __init__(self, work):
        self.intercept = np.load(os.path.join(work, "intercept.npy"))
        self.entries = np.load(os.path.join(work, "entries.npy"))
        self.blocks = json.load(open(os.path.join(work, "blocks.json")))
        self.coef = np.load(os.path.join(work, "coef_f32.npy"), mmap_mode="r")
        self.n_r, self.cols_r, _ = region_layout()

    def block(self, b, variant):
        W = np.asarray(self.coef[b["coef_offset"]:b["coef_offset"] + b["m"] * b["k"]], np.float32).reshape(b["m"], b["k"])
        if variant in ("f16", "f16h32"):
            W = W.astype(np.float16).astype(np.float32)
        elif variant == "i8":
            scale = np.abs(W).max(1, keepdims=True) / 127.0
            scale[scale == 0] = 1.0
            W = (np.clip(np.rint(W / scale), -127, 127) * scale).astype(np.float32)
        return W

    def predict(self, Bs, variant="f32"):
        """canonical-unit prediction (N x entries) for PCA weights Bs (N x 1198), HF -1."""
        Yh = np.tile(self.intercept, (len(Bs), 1))
        for b in self.blocks:
            if b["k"] == 0:
                continue
            ent = self.entries[b["entry_offset"]:b["entry_offset"] + b["m"]]
            bcols = np.concatenate([self.cols_r[r] for r in b["regions"]])
            Yh[:, ent] += Bs[:, bcols] @ self.block(b, variant).T.astype(np.float64)
        return Yh


# ------------------------------------------------------------------------------------------------ HF offsets
def step_hf(a):
    Y, B, attr, idx = open_work(a)
    S = idx["samples"]
    n = idx["n_jg"]
    p0 = next(i for i, s in enumerate(S) if s["phase"] == "P" and s["k"] == 0)
    hs = {s["k"]: i for i, s in enumerate(S) if s["phase"] == "H"}
    assert all(S[i]["hf"] == k for k, i in hs.items())
    D = np.lib.format.open_memmap(os.path.join(a.work, "hf_offsets.npy"), mode="w+", dtype=np.float32, shape=(NUM_HF, n))
    y0 = np.asarray(Y[p0, :n], np.float64)
    for h in range(NUM_HF):
        D[h] = (np.asarray(Y[hs[h], :n], np.float64) - y0) if h in hs else 0.0
    D.flush()
    t = attr[:n] < 3
    log(f"hf offsets: {len(hs)} of {NUM_HF}; |d| translation max {np.abs(D[:, t]).max():.3e}, rotation max {np.abs(D[:, ~t]).max():.3e}")


# ------------------------------------------------------------------------------------------------ validation (values)
def step_validate(a):
    Y, B, attr, idx = open_work(a)
    S = idx["samples"]
    n = idx["n_jg"]
    model = Model(a.work)
    D = np.load(os.path.join(a.work, "hf_offsets.npy"), mmap_mode="r")
    rng = np.random.default_rng(0)
    train_ref = sorted(rng.choice([i for i, s in enumerate(S) if s["phase"] == "R"], 20, replace=False).tolist())
    sel = [i for i, s in enumerate(S) if s["phase"] in HELD_OUT] + train_ref
    phases = [S[i]["phase"] if S[i]["phase"] in HELD_OUT else "R(train)" for i in sel]
    yc = np.stack([np.asarray(Y[i, :n], np.float64) for i in sel])
    scale = np.array([S[i]["s"] for i in sel])
    hf = np.array([S[i]["hf"] for i in sel])
    t = attr[:n] < 3
    r_ = (attr[:n] >= 3) & (attr[:n] < 6)
    report = {}
    for variant in VARIANTS:
        yh = model.predict(B[sel], variant)
        hf_prec = np.float32 if variant in ("f32", "f16h32") else np.float16
        for j, h in enumerate(hf):
            if h >= 0:
                yh[j] += np.asarray(D[h], np.float32).astype(hf_prec).astype(np.float64)
        err = np.abs(yh - yc)
        err[:, t] *= scale[:, None]                      # back to cloud units (cm)
        rep = {}
        for ph in sorted(set(phases)):
            rows_ = [j for j, p in enumerate(phases) if p == ph]
            et, er = err[np.ix_(rows_, np.nonzero(t)[0])], err[np.ix_(rows_, np.nonzero(r_)[0])]
            rep[ph] = {"n": len(rows_), "T_cm_max": float(et.max()), "T_cm_mean": float(et.mean()),
                       "T_cm_p99_9": float(np.percentile(et, 99.9)), "R_deg_max": float(er.max()),
                       "R_deg_mean": float(er.mean()), "R_deg_p99_9": float(np.percentile(er, 99.9)),
                       "worst_sample": S[sel[rows_[int(np.argmax(err[rows_].max(1)))]]]["id"]}
            log(variant, ph, rep[ph])
        report[variant] = rep
        # predicted values in cloud units, P0000 layout order, for the RigLogic validation in the editor
        pdir = os.path.join(a.work, "pred", variant)
        os.makedirs(pdir, exist_ok=True)
        for j, i in enumerate(sel):
            if phases[j] in HELD_OUT:
                v = yh[j].copy()
                v[t] *= scale[j]
                v.astype(np.float32).tofile(os.path.join(pdir, S[i]["id"] + ".f32"))
        del yh, err
    json.dump(report, open(os.path.join(a.work, "validation_values.json"), "w"), indent=1)


# ------------------------------------------------------------------------------------------------ export
def step_export(a):
    os.makedirs(a.out, exist_ok=True)
    Y, B, attr, idx = open_work(a)
    n = idx["n_jg"]
    model = Model(a.work)
    n_r, _, names = region_layout()
    sizes = {}

    def write(name, arr):
        p = os.path.join(a.out, name)
        np.ascontiguousarray(arr).tofile(p)
        sizes[name] = os.path.getsize(p)

    write("rig_intercept_f32.bin", model.intercept.astype(np.float32))
    write("rig_entries_u32.bin", model.entries.astype(np.uint32))
    with open(os.path.join(a.out, "rig_coef_f16.bin"), "wb") as f16, open(os.path.join(a.out, "rig_coef_i8.bin"), "wb") as i8, \
            open(os.path.join(a.out, "rig_coef_i8_scale_f32.bin"), "wb") as i8s:
        for b in model.blocks:
            if b["k"] == 0:
                continue
            W = model.block(b, "f32")
            W.astype(np.float16).tofile(f16)
            sc = np.abs(W).max(1) / 127.0
            sc[sc == 0] = 1.0
            np.clip(np.rint(W / sc[:, None]), -127, 127).astype(np.int8).tofile(i8)
            sc.astype(np.float32).tofile(i8s)
    for nme in ("rig_coef_f16.bin", "rig_coef_i8.bin", "rig_coef_i8_scale_f32.bin"):
        sizes[nme] = os.path.getsize(os.path.join(a.out, nme))
    D = np.load(os.path.join(a.work, "hf_offsets.npy"), mmap_mode="r")
    with open(os.path.join(a.out, "hf_offsets_f16.bin"), "wb") as f, open(os.path.join(a.out, "hf_offsets_f32.bin"), "wb") as g:
        for h in range(D.shape[0]):
            np.asarray(D[h], np.float32).astype(np.float16).tofile(f)
            np.asarray(D[h], np.float32).tofile(g)
    for nme in ("hf_offsets_f16.bin", "hf_offsets_f32.bin"):
        sizes[nme] = os.path.getsize(os.path.join(a.out, nme))
    # the cloud joint-group layout (from harvest P0000): per group LODs, input, output and joint indices
    p0 = os.path.join(a.harvest, "samples", "P0000", "arrays")
    d0 = R.DnaArrays(p0)
    for src, nme in (("jg_inputs.u16", "layout_jg_inputs_u16.bin"), ("jg_outputs.u16", "layout_jg_outputs_u16.bin"),
                     ("jg_joints.u16", "layout_jg_joints_u16.bin")):
        write(nme, d0.arr(src, np.uint16))
    groups = [{"lods": g["lods"], "n_in": g["n_in"], "n_out": g["n_out"], "n_joints": g["n_joints"], "off_in": g["off_in"],
               "off_out": g["off_out"], "off_joints": g["off_joints"], "off_val": g["off_val"]} for g in d0.info["joint_groups"]]
    blocks, nnz_i8 = [], 0
    off16 = 0
    for b in model.blocks:
        if b["k"] == 0:
            blocks.append({"regions": [], "k": 0, "m": b["m"], "entry_offset": b["entry_offset"], "coef_offset": None})
            continue
        blocks.append({"regions": b["regions"], "k": b["k"], "m": b["m"], "entry_offset": b["entry_offset"], "coef_offset": off16})
        off16 += b["m"] * b["k"]
    region_ranges, o = [], 0
    for s in n_r:
        region_ranges.append([o, o + int(s)])
        o += int(s)
    manifest = {
        "format": "mwh-rig-model/1", "model_version_identifier": "xB32EJPg", "rig_type": "JOINTS_ONLY", "refinement": "NONE",
        "entries": n, "joint_rows": d0.info["joint_rows"], "joint_cols": d0.info["joint_cols"], "joint_groups": groups,
        "pca_regions": [{"name": names[r], "range": region_ranges[r]} for r in range(22)],
        "inputs": "PCA weights = the 1198 per-patch weights of PatchBlendModel::State::SerializeToVector (skip the per-patch "
                  "scale, quaternion, translation and mode count), in patch order",
        "predict": "y = intercept; for each block: y[entries[entry_offset + i]] += dot(coef[coef_offset + i*k : +k], "
                   "pca[concat(regions ranges)]); if hf >= 0: y += hf_offsets[hf]; y[attr < 3] *= to_target_scale",
        "attr": "attr of entry e = (joint-group output index of e) % 9; 0..2 translation (cm), 3..5 rotation (deg), 6..8 scale",
        "entry_order": "jg values order of the P0000 layout: groups in order, row-major per group (rows = outputs, cols = inputs)",
        "coef_f16": "rig_coef_f16.bin, float16, entry-major per block", "coef_i8": "rig_coef_i8.bin int8 x rig_coef_i8_scale_f32.bin "
                    "(one float32 scale per entry, entries in block order)",
        "hf_offsets": f"hf_offsets_f16.bin / hf_offsets_f32.bin: {D.shape[0]} rows x {n} values (HF index h = row h)",
        "prune": PRUNE, "blocks": blocks, "file_bytes": sizes,
        "validation": json.load(open(os.path.join(a.work, "validation_values.json"))) if os.path.exists(os.path.join(a.work, "validation_values.json")) else None,
    }
    manifest["recommended"] = ("rig_intercept_f32.bin + rig_entries_u32.bin + rig_coef_f16.bin + one row of hf_offsets_f32.bin "
                               "(validated: <= 8e-4 cm / 2.7e-3 deg outside the 6 mouthLipsSticky columns); "
                               "int8 coefficients fail the 1e-3 cm / 1e-2 deg target, fp16 HF rows fail it on HF-heavy rigs")
    for extra in ("coverage.json", "validation_values.json", "validation_breakdown.json", "validation_riglogic.json"):
        p = os.path.join(a.work, extra)
        if os.path.exists(p):
            manifest.setdefault("reports", {})[extra[:-5]] = json.load(open(p))
    json.dump(manifest, open(os.path.join(a.out, "manifest.json"), "w"))
    log("export:", {k: f"{v / 2**20:.1f} MiB" for k, v in sizes.items()})


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--harvest", default=os.path.join(os.environ.get("MWH_CLOUD", "Saved/Cloud"), "riglab", "harvest"))
    ap.add_argument("--work", default=os.path.join(os.environ.get("MWH_CLOUD", "Saved/Cloud"), "riglab_fit"))
    ap.add_argument("--out", default=os.path.join(os.environ.get("MWH_CLOUD", "Saved/Cloud"), "riglab", "model"))
    ap.add_argument("--steps", default="load,coverage,fit,hf,validate,export")
    ap.add_argument("--with-rbf", action="store_true", help="also load the (derived) RBF pose outputs as targets")
    a = ap.parse_args()
    for st in a.steps.split(","):
        {"load": step_load, "coverage": step_coverage, "fit": step_fit, "hf": step_hf,
         "validate": step_validate, "export": step_export}[st.strip()](a)


if __name__ == "__main__":
    main()
