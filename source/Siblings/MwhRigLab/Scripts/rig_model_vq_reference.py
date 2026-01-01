# Reference decoder of the variable-step integer rig model (manifest_vq.json + rig_vq_*.bin + hf_offsets_i16row.bin, plus the
# shared manifest.json / rig_entries_u32.bin / layout_jg_outputs_u16.bin of the fp16 model). This is the arithmetic the
# browser has to reproduce. Usage:
#   rig_model_vq_reference.py <model dir> <request_solver_coefficients.f32> <hf> <to_target_scale> <out values.f32> [compare.f32]
import json
import os
import sys
import zlib

import numpy as np


def pca_weights(state):
    n, i, w = int(round(state[0])), 1, []
    for _ in range(n):
        m = int(round(state[i + 8]))
        w.append(state[i + 9:i + 9 + m])
        i += 9 + m
    return np.concatenate(w).astype(np.float64)


def load_block_ints(path):
    """Yields the integer coefficients of each block (version 2: one set of 3 deflate byte-plane streams per block)."""
    with open(path, "rb") as f:
        data = f.read()
    assert data[:4] == b"MWHQ"
    version, nblocks, planes = np.frombuffer(data, np.uint32, 3, 4)
    assert version == 2
    table = np.frombuffer(data, np.uint64, nblocks * (1 + planes), 16).reshape(nblocks, 1 + planes).astype(np.int64)
    off = 16 + table.size * 8
    for count, *lens in table:
        zz = np.zeros(count, np.uint32)
        for p in range(planes):
            b = np.frombuffer(zlib.decompress(data[off:off + lens[p]]), np.uint8)
            assert len(b) == count
            zz |= b.astype(np.uint32) << np.uint32(8 * p)
            off += lens[p]
        yield (zz >> 1).astype(np.int64) ^ -(zz & 1).astype(np.int64)          # un-zigzag


def predict(model_dir, pca, hf, scale):
    man = json.load(open(os.path.join(model_dir, "manifest.json")))
    n = man["entries"]
    y = np.fromfile(os.path.join(model_dir, "rig_vq_intercept_f32.bin"), np.float32).astype(np.float64)
    entries = np.fromfile(os.path.join(model_dir, "rig_entries_u32.bin"), np.uint32)
    steps = np.fromfile(os.path.join(model_dir, "rig_vq_steps_f32.bin"), np.float32).astype(np.float64)
    blocks = load_block_ints(os.path.join(model_dir, "rig_vq_coef.bin"))
    ranges = [r["range"] for r in man["pca_regions"]]
    for b in man["blocks"]:
        if not b["k"]:
            continue
        x = np.concatenate([pca[ranges[r][0]:ranges[r][1]] for r in b["regions"]])
        Q = next(blocks).reshape(b["m"], b["k"]).astype(np.float64)
        e0 = b["entry_offset"]
        y[entries[e0:e0 + b["m"]]] += steps[e0:e0 + b["m"]] * (Q @ x)
    outs = np.fromfile(os.path.join(model_dir, "layout_jg_outputs_u16.bin"), np.uint16)
    outrow = np.concatenate([np.repeat(outs[g["off_out"]:g["off_out"] + g["n_out"]], g["n_in"]) for g in man["joint_groups"]]).astype(np.int64)
    if hf >= 0:
        n_rows = json.load(open(os.path.join(model_dir, "manifest_vq.json")))["hf_scale_rows"]
        chunk = n_rows * 4 + n * 2
        with open(os.path.join(model_dir, "hf_offsets_i16row.bin"), "rb") as f:
            f.seek(hf * chunk)
            s = np.frombuffer(f.read(n_rows * 4), np.float32).astype(np.float64)
            qh = np.frombuffer(f.read(n * 2), np.int16).astype(np.float64)
        y += qh * s[outrow]
    y[(outrow % 9) < 3] *= scale
    return y


if __name__ == "__main__":
    model_dir, coef_file, hf, scale, out = sys.argv[1], sys.argv[2], int(sys.argv[3]), float(sys.argv[4]), sys.argv[5]
    y = predict(model_dir, pca_weights(np.fromfile(coef_file, np.float32)), hf, scale)
    y.astype(np.float32).tofile(out)
    if len(sys.argv) > 6:
        ref = np.fromfile(sys.argv[6], np.float32)
        print("max |reference decoder - experiment pipeline|:", float(np.abs(y - ref).max()))
