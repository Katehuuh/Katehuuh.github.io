# 8-bit model experiments for the local face-rig predictor (numpy; rigvenv). Builds a quantized copy of every coverage
# block of the fitted fp32 model, predicts the 99 held-out rigs, reports value-level errors (cloud units, the 6
# mouthLipsSticky columns excluded), the coefficient size, and (--write-pred) writes <work>\pred\<variant>\<id>.f32 for the
# engine RigLogic check (riglab_validate.py --variants <variant> --e2e-variants none).
#
# Coefficient schemes (W = block m x k, rows = DNA values, columns = PCA inputs of the block's regions):
#   f16            fp16 reference
#   rowi8          int8, one fp32 scale per row
#   g<G>           int8 RTN, one fp16 scale per group of G consecutive inputs of a row (symmetric)
#   g<G>n          same on the input-normalised weights w * sigma_j (sigma = std of PCA weight j over the calibration set)
#   g<G>na         asymmetric (fp16 scale + uint8 zero point) on normalised weights
#   q<G>n          GPTQ (error-aware rounding with the calibration input covariance) + groups of G on normalised weights
#   suffix b       bias correction: the mean quantisation error over the calibration set is folded into the fp32 intercept
#   mix_<base>_<tT>_<tR>  <base> int8, but rows whose calibration error exceeds tT (translation, cm) / tR (rotation, deg) stay fp16
# HF table schemes (--hf): f32, f16, i16g<G> (int16, one fp32 scale per G consecutive values), i8g<G> (int8, fp16 scale per group)
import argparse
import json
import os
import sys
import time

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import fit_rig_model as F  # noqa: E402
import riglab_db as R  # noqa: E402

W_DIR = os.path.join(os.environ.get("MWH_CLOUD", "Saved/Cloud"), "riglab_fit")   # the same folder as fit_rig_model.py --work


def log(*a):
    print(time.strftime("%H:%M:%S"), *a, flush=True)


class Ctx:
    def __init__(self):
        self.model = F.Model(W_DIR)
        self.Y = np.load(os.path.join(W_DIR, "Y.npy"), mmap_mode="r")
        self.B = np.load(os.path.join(W_DIR, "B.npy"))
        self.attr = np.load(os.path.join(W_DIR, "attr.npy"))
        idx = json.load(open(os.path.join(W_DIR, "index.json")))
        self.S = idx["samples"]
        cols = np.load(os.path.join(W_DIR, "jg_cols.npy"))
        d0 = R.DnaArrays(os.path.join(os.environ.get("MWH_CLOUD", "Saved/Cloud"), "riglab", "harvest", "samples", "P0000", "arrays"))
        raw = d0.raw_controls
        self.sticky = np.isin(cols, [raw.index(n) for n in raw if "LipsSticky" in n])
        self.train = np.array([i for i, s in enumerate(self.S) if s["phase"] in F.TRAIN_PHASES])
        self.held = np.array([i for i, s in enumerate(self.S) if s["phase"] in F.HELD_OUT])
        self.mu = self.B[self.train].mean(0)
        self.sig = self.B[self.train].std(0)
        self.sig[self.sig < 1e-6] = 1.0
        self.Xc = (self.B[self.train] - self.mu) / self.sig            # normalised, centred calibration inputs
        self.D = np.load(os.path.join(W_DIR, "hf_offsets.npy"), mmap_mode="r")
        self.scale = np.array([self.S[i]["s"] for i in self.held])
        self.hf = np.array([self.S[i]["hf"] for i in self.held])
        self.phase = np.array([self.S[i]["phase"] for i in self.held])
        self.t = self.attr < 3
        self.r = (self.attr >= 3) & (self.attr < 6)


# ------------------------------------------------------------------------------------------------ quantisers
def f16(W):
    return W.astype(np.float16).astype(np.float32), W.size * 2


def rowi8(W):
    s = np.abs(W).max(1, keepdims=True) / 127.0
    s[s == 0] = 1.0
    return (np.clip(np.rint(W / s), -127, 127) * s).astype(np.float32), W.size + W.shape[0] * 4


def _fp16_scale(s):
    s16 = s.astype(np.float16).astype(np.float32)
    s16[s16 == 0] = 1.0
    return s16


def groups_rtn(Wn, G, asym=False):
    m, k = Wn.shape
    ng = -(-k // G)
    Wp = np.pad(Wn, ((0, 0), (0, ng * G - k)))
    Wg = Wp.reshape(m, ng, G)
    if not asym:
        s = _fp16_scale(np.abs(Wg).max(2) / 127.0)
        q = np.clip(np.rint(Wg / s[:, :, None]), -127, 127)
        Wq = q * s[:, :, None]
        nbytes = m * k + m * ng * 2
    else:
        lo, hi = Wg.min(2), Wg.max(2)
        s = _fp16_scale((hi - lo) / 255.0)
        z = np.clip(np.rint(-lo / s), 0, 255)
        q = np.clip(np.rint(Wg / s[:, :, None]) + z[:, :, None], 0, 255)
        Wq = (q - z[:, :, None]) * s[:, :, None]
        nbytes = m * k + m * ng * 3
    return Wq.reshape(m, ng * G)[:, :k].astype(np.float32), nbytes


def gptq(Wn, X, G, damp=0.01, blk=128):
    """GPTQ with per-row groups of G columns (symmetric int8, fp16 scales) on normalised weights; X = calibration inputs (n x k)."""
    m, k = Wn.shape
    H = X.T @ X / len(X)
    H += damp * np.mean(np.diag(H)) * np.eye(k)
    Hinv = np.linalg.cholesky(np.linalg.inv(H)).T          # upper triangular, Hinv_full = U^T U
    Wc = Wn.astype(np.float64).copy()
    Q = np.zeros_like(Wc)
    blk = max(G, (blk // G) * G)
    scale = np.ones(m)
    for i1 in range(0, k, blk):
        i2 = min(i1 + blk, k)
        W1 = Wc[:, i1:i2].copy()
        E1 = np.zeros_like(W1)
        U1 = Hinv[i1:i2, i1:i2]
        for i in range(i2 - i1):
            col = i1 + i
            if col % G == 0:
                scale = _fp16_scale(np.abs(W1[:, i:i + G]).max(1) / 127.0).astype(np.float64)
            w = W1[:, i]
            q = np.clip(np.rint(w / scale), -127, 127) * scale
            Q[:, col] = q
            err = (w - q) / U1[i, i]
            W1[:, i + 1:] -= np.outer(err, U1[i, i + 1:])
            E1[:, i] = err
        Wc[:, i2:] -= E1 @ Hinv[i1:i2, i2:]
    ng = -(-k // G)
    return Q.astype(np.float32), m * k + m * ng * 2


def quantize_block(ctx, b, scheme):
    """-> (dequantised W (m x k), coef bytes, intercept delta for the block's rows (bias correction), fp32 W)"""
    base = scheme
    bias = base.endswith("b")
    if bias:
        base = base[:-1]
    Wf = ctx.model.block(b, "f32")
    bc = np.concatenate([ctx.model.cols_r[r] for r in b["regions"]])
    sg = ctx.sig[bc].astype(np.float32)
    if base == "f32":
        Wq, n = Wf.copy(), Wf.size * 4
    elif base == "f16":
        Wq, n = f16(Wf)
    elif base == "rowi8":
        Wq, n = rowi8(Wf)
    elif base.startswith("g"):
        norm = base.endswith("n") or base.endswith("na")
        asym = base.endswith("na")
        G = int(base[1:].rstrip("na"))
        Wq, n = groups_rtn(Wf * sg[None, :] if norm else Wf, G, asym)
        if norm:
            Wq = Wq / sg[None, :]
    elif base.startswith("q"):
        G = int(base[1:].rstrip("n"))
        Wq, n = gptq(Wf * sg[None, :], ctx.Xc[:, bc], G)
        Wq = Wq / sg[None, :]
    else:
        raise ValueError(scheme)
    dint = ((Wf - Wq).astype(np.float64) @ ctx.mu[bc]) if bias else np.zeros(b["m"])
    return Wq, n, dint, Wf, bc


def run_variant(ctx, v, hf_scheme, write_pred):
    """Streams over the blocks (low memory): quantise, optional mixed-precision row selection, accumulate the held-out
    prediction. Returns (report, coef bytes, rows kept in fp16 or None)."""
    mix = v.startswith("mix_")
    if mix:
        _, scheme, tT, tR = v.split("_")
        tT, tR = float(tT), float(tR)
        G = int("".join(ch for ch in scheme[1:] if ch.isdigit()))
    else:
        scheme = v
    m = ctx.model
    yh = np.tile(m.intercept, (len(ctx.held), 1))
    nbytes, kept = 0, 0
    for b in m.blocks:
        Wq, n, dint, Wf, bc = quantize_block(ctx, b, scheme)
        ent = m.entries[b["entry_offset"]:b["entry_offset"] + b["m"]]
        if mix:
            Xb = ctx.B[np.ix_(ctx.train, bc)] - (ctx.mu[bc] if scheme.endswith("b") else 0.0)
            err = np.abs(Xb @ (Wf - Wq).T.astype(np.float64)).max(0)          # per row, over the calibration set
            keep = err > np.where(ctx.attr[ent] < 3, tT / 1.2, tR)
            if keep.any():
                Wq[keep] = Wf[keep].astype(np.float16).astype(np.float32)
                dint[keep] = 0.0
            kept += int(keep.sum())
            ng = -(-b["k"] // G)
            n = int((~keep).sum()) * (b["k"] + ng * 2) + int(keep.sum()) * b["k"] * 2
        nbytes += n
        yh[:, ent] += ctx.B[np.ix_(ctx.held, bc)] @ Wq.T.astype(np.float64) + dint
        del Wq, Wf
    if mix:
        nbytes += len(m.intercept) // 8                    # 1 bit per row: int8 or fp16
    for j, h in enumerate(ctx.hf):
        if h >= 0:
            yh[j] += hf_row(ctx, h, hf_scheme)
    ns = ~ctx.sticky
    rep = {p: {"T_cm_max": 0.0, "R_deg_max": 0.0} for p in ("V1", "V2", "V3")}
    name = v if hf_scheme == "f32" else f"{v}__hf{hf_scheme}"
    pdir = os.path.join(W_DIR, "pred", name)
    if write_pred:
        os.makedirs(pdir, exist_ok=True)
    for j, i in enumerate(ctx.held):
        y = np.asarray(ctx.Y[i], np.float64)
        e = np.abs(yh[j] - y)
        e[ctx.t] *= ctx.scale[j]
        p = rep[ctx.phase[j]]
        p["T_cm_max"] = max(p["T_cm_max"], float(e[ctx.t & ns].max()))
        p["R_deg_max"] = max(p["R_deg_max"], float(e[ctx.r & ns].max()))
        if write_pred:
            v_ = yh[j].copy()
            v_[ctx.t] *= ctx.scale[j]
            v_.astype(np.float32).tofile(os.path.join(pdir, ctx.S[i]["id"] + ".f32"))
    rep["T_cm_max"] = max(rep[p]["T_cm_max"] for p in ("V1", "V2", "V3"))
    rep["R_deg_max"] = max(rep[p]["R_deg_max"] for p in ("V1", "V2", "V3"))
    return name, rep, nbytes, (kept if mix else None)

def gptq_rowstep(W, X, d, damp=0.01, blk=128):
    """GPTQ with one uniform step per row (no clipping: unbounded integers, entropy coded later). X = centred inputs."""
    m, k = W.shape
    H = X.T @ X / len(X)
    H += damp * np.mean(np.diag(H)) * np.eye(k)
    U = np.linalg.cholesky(np.linalg.inv(H)).T
    Wc = W.astype(np.float64).copy()
    Q = np.zeros((m, k), np.int64)
    for i1 in range(0, k, blk):
        i2 = min(i1 + blk, k)
        W1 = Wc[:, i1:i2].copy()
        E1 = np.zeros_like(W1)
        U1 = U[i1:i2, i1:i2]
        for i in range(i2 - i1):
            q = np.rint(W1[:, i] / d)
            Q[:, i1 + i] = q
            err = (W1[:, i] - q * d) / U1[i, i]
            W1[:, i + 1:] -= np.outer(err, U1[i, i + 1:])
            E1[:, i] = err
        Wc[:, i2:] -= E1 @ U[i1:i2, i2:]
    return Q


def run_vstep(ctx, v, hf_scheme, write_pred):
    """vstep_<tT>_<tR>[_q]: one uniform quantisation step per row, chosen from the calibration error so that the row stays
    under tT (cm, translation rows; /1.2 for the scale) / tR (deg); optional GPTQ rounding; integers are entropy coded
    (size = zlib on byte planes, and the Shannon entropy of the integer stream). Bias correction always on."""
    parts = v.split("_")
    tT, tR = float(parts[1]), float(parts[2])
    use_q = len(parts) > 3 and parts[3] == "q"
    m = ctx.model
    yh = np.tile(m.intercept, (len(ctx.held), 1))
    ints = []
    steps = np.zeros(len(m.intercept), np.float32)
    for b in m.blocks:
        Wf = m.block(b, "f32").astype(np.float64)
        bc = np.concatenate([m.cols_r[r] for r in b["regions"]])
        ent = m.entries[b["entry_offset"]:b["entry_offset"] + b["m"]]
        Xb = ctx.B[np.ix_(ctx.train, bc)] - ctx.mu[bc]
        tau = np.where(ctx.attr[ent] < 3, tT / 1.2, tR)
        d0 = np.abs(Wf).max(1) / 127.0
        d0[d0 == 0] = 1.0
        e0 = np.abs(Xb @ (Wf - np.rint(Wf / d0[:, None]) * d0[:, None]).T).max(0)
        d = d0 * np.clip(0.8 * tau / np.maximum(e0, 1e-30), 1.0 / 4096, 64.0)
        d = d.astype(np.float32).astype(np.float64)
        for _ in range(6):
            Q = gptq_rowstep(Wf, Xb, d) if use_q else np.rint(Wf / d[:, None]).astype(np.int64)
            err = np.abs(Xb @ (Wf - Q * d[:, None]).T).max(0)
            bad = err > tau
            if not bad.any():
                break
            d = np.where(bad, d * 0.5, d).astype(np.float32).astype(np.float64)
        Wq = Q * d[:, None]
        dint = (Wf - Wq) @ ctx.mu[bc]
        yh[:, ent] += ctx.B[np.ix_(ctx.held, bc)] @ Wq.T + dint
        ints.append(Q.ravel().astype(np.int32))
        steps[ent] = d
    allq = np.concatenate(ints)
    rng_max = int(np.abs(allq).max())
    vals, cnt = np.unique(allq, return_counts=True)
    p = cnt / cnt.sum()
    entropy_bits = float(-(p * np.log2(p)).sum())
    import zlib
    zz = ((allq.astype(np.int64) << 1) ^ (allq.astype(np.int64) >> 63)).astype(np.uint32)   # zigzag
    zbytes = sum(len(zlib.compress(((zz >> (8 * p_)) & 0xFF).astype(np.uint8).tobytes(), 9)) for p_ in range(3))
    del zz
    for j, h in enumerate(ctx.hf):
        if h >= 0:
            yh[j] += hf_row(ctx, h, hf_scheme)
    ns = ~ctx.sticky
    rep = {p_: {"T_cm_max": 0.0, "R_deg_max": 0.0} for p_ in ("V1", "V2", "V3")}
    name = v if hf_scheme == "f32" else f"{v}__hf{hf_scheme}"
    pdir = os.path.join(W_DIR, "pred", name)
    if write_pred:
        os.makedirs(pdir, exist_ok=True)
    for j, i in enumerate(ctx.held):
        e = np.abs(yh[j] - np.asarray(ctx.Y[i], np.float64))
        e[ctx.t] *= ctx.scale[j]
        r_ = rep[ctx.phase[j]]
        r_["T_cm_max"] = max(r_["T_cm_max"], float(e[ctx.t & ns].max()))
        r_["R_deg_max"] = max(r_["R_deg_max"], float(e[ctx.r & ns].max()))
        if write_pred:
            v_ = yh[j].copy()
            v_[ctx.t] *= ctx.scale[j]
            v_.astype(np.float32).tofile(os.path.join(pdir, ctx.S[i]["id"] + ".f32"))
    rep["T_cm_max"] = max(rep[p_]["T_cm_max"] for p_ in ("V1", "V2", "V3"))
    rep["R_deg_max"] = max(rep[p_]["R_deg_max"] for p_ in ("V1", "V2", "V3"))
    rep.update({"int_range": rng_max, "entropy_bits_per_coef": entropy_bits, "entropy_MiB": entropy_bits * len(allq) / 8 / 2**20,
                "zlib_byteplanes_MiB": zbytes / 2**20, "steps_MiB": len(steps) * 4 / 2**20})
    if write_pred:
        np.save(os.path.join(W_DIR, f"vstep_{name}_ints.npy"), allq.astype(np.int32))
        np.save(os.path.join(W_DIR, f"vstep_{name}_steps.npy"), steps)
    return name, rep, zbytes + len(steps) * 4, None

# ------------------------------------------------------------------------------------------------ HF table
def hf_row(ctx, h, scheme):
    d = np.asarray(ctx.D[h], np.float32)
    if scheme == "f32":
        return d.astype(np.float64)
    if scheme == "f16":
        return d.astype(np.float16).astype(np.float64)
    n = len(d)
    if scheme == "i16row":
        # one fp32 scale per joint-group output row (= DNA output index joint*9+attr; every value of a row has one attribute)
        if not hasattr(ctx, "outrow"):
            ctx.outrow = np.load(os.path.join(W_DIR, "jg_rows.npy"))
        s = np.zeros(int(ctx.outrow.max()) + 1)
        np.maximum.at(s, ctx.outrow, np.abs(d.astype(np.float64)))
        s = (s / 32767.0).astype(np.float32).astype(np.float64)
        s[s == 0] = 1.0
        return np.clip(np.rint(d / s[ctx.outrow]), -32767, 32767) * s[ctx.outrow]
    G = int(scheme.split("g")[1])
    ng = -(-n // G)
    dg = np.pad(d, (0, ng * G - n)).reshape(ng, G)
    if scheme.startswith("i16s"):
        # translation and rotation values get separate groups (a shared group would give the cm values a degree-sized step)
        out = np.zeros(n)
        for sel in (ctx.t, ~ctx.t):
            x = d[sel]
            ngs = -(-len(x) // G)
            xg = np.pad(x, (0, ngs * G - len(x))).reshape(ngs, G)
            s = np.abs(xg).max(1) / 32767.0
            s[s == 0] = 1.0
            out[sel] = (np.clip(np.rint(xg / s[:, None]), -32767, 32767) * s[:, None]).reshape(-1)[:len(x)]
        return out
    if scheme.startswith("i16"):
        s = np.abs(dg).max(1) / 32767.0
        s[s == 0] = 1.0
        q = np.clip(np.rint(dg / s[:, None]), -32767, 32767) * s[:, None]
    else:
        s = _fp16_scale(np.abs(dg).max(1) / 127.0)
        q = np.clip(np.rint(dg / s[:, None]), -127, 127) * s[:, None]
    return q.reshape(-1)[:n].astype(np.float64)


def hf_bytes(n, scheme):
    if scheme == "f32":
        return n * 4
    if scheme == "f16":
        return n * 2
    if scheme == "i16row":
        return n * 2 + 7830 * 4
    G = int(scheme.split("g")[1])
    ng = -(-n // G)
    return n * 2 + ng * 4 if scheme.startswith("i16") else n + ng * 2


def export_vstep(ctx, v, hf_scheme, out_dir):
    """Writes the variable-step integer model (RTN, bias corrected) next to the fp16 model:
    rig_vq_coef.bin (header + 3 deflate-compressed byte planes of the zigzag integers), rig_vq_steps_f32.bin,
    rig_vq_intercept_f32.bin, hf_offsets_i16row.bin, manifest_vq.json."""
    import zlib
    parts = v.split("_")
    tT, tR = float(parts[1]), float(parts[2])
    m = ctx.model
    intercept = m.intercept.astype(np.float64).copy()
    steps = np.zeros(len(m.intercept), np.float32)
    ints = []
    for b in m.blocks:
        Wf = m.block(b, "f32").astype(np.float64)
        bc = np.concatenate([m.cols_r[r] for r in b["regions"]])
        ent = m.entries[b["entry_offset"]:b["entry_offset"] + b["m"]]
        Xb = ctx.B[np.ix_(ctx.train, bc)] - ctx.mu[bc]
        tau = np.where(ctx.attr[ent] < 3, tT / 1.2, tR)
        d0 = np.abs(Wf).max(1) / 127.0
        d0[d0 == 0] = 1.0
        e0 = np.abs(Xb @ (Wf - np.rint(Wf / d0[:, None]) * d0[:, None]).T).max(0)
        d = (d0 * np.clip(0.8 * tau / np.maximum(e0, 1e-30), 1.0 / 4096, 64.0)).astype(np.float32).astype(np.float64)
        for _ in range(6):
            Q = np.rint(Wf / d[:, None]).astype(np.int64)
            bad = np.abs(Xb @ (Wf - Q * d[:, None]).T).max(0) > tau
            if not bad.any():
                break
            d = np.where(bad, d * 0.5, d).astype(np.float32).astype(np.float64)
        intercept[ent] += (Wf - Q * d[:, None]) @ ctx.mu[bc]
        steps[b["entry_offset"]:b["entry_offset"] + b["m"]] = d      # block entry order (= rig_entries_u32.bin order)
        # per block: 3 deflate streams (byte planes of the zigzag integers) -> the browser decodes one block at a time
        zz = ((Q << 1) ^ (Q >> 63)).astype(np.uint32).ravel()
        assert int(zz.max()) < (1 << 24)
        ints.append((zz.size, [zlib.compress(((zz >> (8 * p)) & 0xFF).astype(np.uint8).tobytes(), 9) for p in range(3)],
                     int(np.abs(Q).max())))
    os.makedirs(out_dir, exist_ok=True)
    with open(os.path.join(out_dir, "rig_vq_coef.bin"), "wb") as f:
        f.write(b"MWHQ")
        f.write(np.array([2, len(ints), 3], np.uint32).tobytes())
        f.write(np.array([[c] + [len(p) for p in pl] for c, pl, _ in ints], np.uint64).ravel().tobytes())
        for _, pl, _ in ints:
            for p in pl:
                f.write(p)
    total = sum(c for c, _, _ in ints)
    maxint = max(x for _, _, x in ints)
    steps.tofile(os.path.join(out_dir, "rig_vq_steps_f32.bin"))
    intercept.astype(np.float32).tofile(os.path.join(out_dir, "rig_vq_intercept_f32.bin"))
    outrow = np.load(os.path.join(W_DIR, "jg_rows.npy"))
    n_rows = int(outrow.max()) + 1
    with open(os.path.join(out_dir, "hf_offsets_i16row.bin"), "wb") as f:
        for h in range(ctx.D.shape[0]):
            d = np.asarray(ctx.D[h], np.float64)
            s = np.zeros(n_rows)
            np.maximum.at(s, outrow, np.abs(d))
            s = (s / 32767.0).astype(np.float32)
            s[s == 0] = 1.0
            q = np.clip(np.rint(d / s.astype(np.float64)[outrow]), -32767, 32767).astype(np.int16)
            f.write(s.tobytes())
            f.write(q.tobytes())
    sizes = {n_: os.path.getsize(os.path.join(out_dir, n_)) for n_ in
             ("rig_vq_coef.bin", "rig_vq_steps_f32.bin", "rig_vq_intercept_f32.bin", "hf_offsets_i16row.bin")}
    man = {
        "format": "mwh-rig-model-vq/2", "variant": v, "hf": hf_scheme, "hf_scale_rows": n_rows, "hf_count": int(ctx.D.shape[0]), "coefficients": int(total), "max_abs_int": int(maxint),
        "uses_from_manifest_json": "blocks (regions, k, m, entry_offset, coef_offset), pca_regions, joint_groups, layout_*.bin, rig_entries_u32.bin",
        "rig_vq_coef.bin": "'MWHQ', u32 version=2, u32 blocks (= manifest.json blocks with k > 0, in order), u32 planes=3, then per block "
                           "u64 [count, len0, len1, len2], then per block 3 zlib streams (DecompressionStream('deflate')). Plane p of a block "
                           "holds byte p of zigzag(q) = (q << 1) ^ (q >> 31) for each of its m*k coefficients (rows in entry order, k per row).",
        "rig_vq_steps_f32.bin": "one float32 step per row, in rig_entries_u32.bin order; coefficient = q * step",
        "rig_vq_intercept_f32.bin": "float32 per value in joint-group order (bias-corrected for this quantisation)",
        "hf_offsets_i16row.bin": f"{ctx.D.shape[0]} chunks; chunk h = float32 scale[{n_rows}] (index = DNA output index joint*9+attr) "
                                 f"then int16 q[{len(m.intercept)}] in joint-group order; offset = q * scale[output index of the value]",
        "predict": "y = intercept_vq; for each block: y[entries[i]] += step[i] * dot(q_row_i, pca[regions]); if hf >= 0: y += hf_i16row[hf]; "
                   "y[attr < 3] *= to_target_scale",
        "file_bytes": sizes,
    }
    json.dump(man, open(os.path.join(out_dir, "manifest_vq.json"), "w"), indent=1)
    log("exported", {k: f"{x / 2**20:.2f} MiB" for k, x in sizes.items()})

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--variants", default="f16,rowi8,g32,g64,g128,g64n,g64nb,g128nb")
    ap.add_argument("--hf", default="f32")
    ap.add_argument("--write-pred", action="store_true")
    ap.add_argument("--export-vstep", default="", help="variant to export, e.g. vstep_1e-4_7e-4")
    ap.add_argument("--export-dir", default=os.path.join(os.environ.get("MWH_CLOUD", "Saved/Cloud"), "riglab", "model"))
    ap.add_argument("--out", default=os.path.join(W_DIR, "quant_results.json"))
    a = ap.parse_args()
    ctx = Ctx()
    log("context loaded; held-out", len(ctx.held), "calibration", len(ctx.train))
    if a.export_vstep:
        export_vstep(ctx, a.export_vstep, "i16row", a.export_dir)
        return
    results = json.load(open(a.out)) if os.path.exists(a.out) else {}
    fp16_bytes = int(ctx.model.coef.shape[0]) * 2
    for v in a.variants.split(","):
        t0 = time.time()
        hf = a.hf
        kept = None
        if v.startswith("vstep_"):
            name, rep, nbytes, kept = run_vstep(ctx, v, hf, a.write_pred)
        else:
            name, rep, nbytes, kept = run_variant(ctx, v, hf, a.write_pred)

        rep.update({"coef_MiB": nbytes / 2**20, "coef_vs_fp16": nbytes / fp16_bytes, "hf": hf,
                    "hf_row_MiB": hf_bytes(len(ctx.model.intercept), hf) / 2**20, "seconds": round(time.time() - t0, 1)})
        if kept is not None:
            rep["rows_fp16"] = kept
            rep["rows_fp16_fraction"] = kept / len(ctx.model.intercept)
        results[name] = rep
        json.dump(results, open(a.out, "w"), indent=1)
        log(name, {k: (round(x, 7) if isinstance(x, float) else x) for k, x in rep.items() if k not in ("V1", "V2", "V3")})


if __name__ == "__main__":
    main()
