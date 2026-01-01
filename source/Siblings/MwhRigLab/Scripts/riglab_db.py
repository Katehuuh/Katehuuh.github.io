# Offline (numpy) readers for the MetaHuman rig-calibration database and for the DNA array dumps written by
# UMwhRigLabLibrary::ExportDnaArrays. Run with a Python with numpy and scipy (numpy, scipy).
#
# Formats (MetaHumanCoreTechLib, nls/serialization/BinarySerialization.h, nrr/IdentityBlendModel.cpp,
# rigcalibration_core/src/ModelData.cpp):
#   Eigen matrix: int32 rows, int32 cols, rows*cols values column-major      std::string: uint32 len + bytes
#   std::vector<std::string>: uint64 count + strings
#   .pca (IdentityBlendModel): [uint32 0x88770001, int32 version] int32 numRegions, mean (D x N),
#        per region: name, modes (D*n_i x m_i), vertexIDs (n_i x 1 int32), weights (n_i x 1), [version>=1: mode names]
#   genecode: int32 numRegions; per region: int32 numExpr, name, mean (K x 1), modes (G x K), numExpr x (name, int32[2] range)
import json
import os
import struct

import numpy as np

DB_DIR = os.path.join(os.environ["MWH_ENGINE"], "Engine", "Plugins", "MetaHuman", "MetaHumanCharacter", "Content", "Face", "IdentityTemplate")
MAGIC = 0x88770001


class _Buf:
    def __init__(self, data):
        self.d = memoryview(data)
        self.i = 0

    def take(self, n):
        v = self.d[self.i:self.i + n]
        self.i += n
        return v

    def i32(self):
        return struct.unpack_from("<i", self.take(4))[0]

    def u32(self):
        return struct.unpack_from("<I", self.take(4))[0]

    def u64(self):
        return struct.unpack_from("<Q", self.take(8))[0]

    def string(self):
        n = self.u32()
        return bytes(self.take(n)).decode("utf-8", "replace")

    def matrix(self, dtype=np.float32):
        r, c = self.i32(), self.i32()
        n = r * c
        a = np.frombuffer(self.take(n * np.dtype(dtype).itemsize), dtype=dtype, count=n)
        return a.reshape((c, r)).T.copy()  # column-major

    def strings(self):
        return [self.string() for _ in range(self.u64())]

    def peek_u32(self):
        return struct.unpack_from("<I", self.d, self.i)[0]


class IdentityBlendModel:
    """Region PCA model: value = base + sum_r W_r * modes_r @ params_r on the region's vertex ids."""

    def __init__(self, path):
        with open(path, "rb") as f:
            b = _Buf(f.read())
        version = -1
        if b.peek_u32() == MAGIC:
            b.u32()
            version = b.i32()
        n_regions = b.i32()
        self.base = b.matrix()  # D x N
        self.D, self.N = self.base.shape
        self.regions = []
        off = 0
        for _ in range(n_regions):
            name = b.string()
            modes = b.matrix()
            vids = b.matrix(np.int32)[:, 0]
            w = b.matrix()[:, 0]
            mode_names = b.strings() if version >= 1 else []
            m = modes.shape[1]
            self.regions.append({"name": name, "modes": modes, "vids": vids, "w": w, "range": (off, off + m),
                                 "mode_names": mode_names})
            off += m
        self.num_params = off
        assert b.i == len(b.d), (path, b.i, len(b.d))

    def region_names(self):
        return [r["name"] for r in self.regions]

    def evaluate(self, params):
        out = self.base.copy()
        flat = out.reshape(-1, order="F")  # index = D*v + k (Eigen column-major)
        for r in self.regions:
            s, e = r["range"]
            contrib = r["modes"] @ params[s:e]  # (D*n_i,)
            idx = (self.D * r["vids"][:, None] + np.arange(self.D)[None, :]).reshape(-1)
            np.add.at(flat, idx, np.repeat(r["w"], self.D) * contrib)
        return flat.reshape((self.D, self.N), order="F")

    def region_matrix(self, r):
        """Dense block of the model matrix for region r: (D*N_r_vids, m_r) with its flat output indices."""
        reg = self.regions[r]
        idx = (self.D * reg["vids"][:, None] + np.arange(self.D)[None, :]).reshape(-1)
        return idx, np.repeat(reg["w"], self.D)[:, None] * reg["modes"]


class GeneCode:
    def __init__(self, path):
        with open(path, "rb") as f:
            b = _Buf(f.read())
        self.regions = {}
        self.order = []
        for _ in range(b.i32()):
            n_expr = b.i32()
            name = b.string()
            mean = b.matrix()[:, 0]
            modes = b.matrix()  # G x K
            ranges = {}
            for _ in range(n_expr):
                en = b.string()
                rg = b.matrix(np.int32)[:, 0]
                ranges[en] = (int(rg[0]), int(rg[1]))
            self.regions[name] = {"mean": mean, "modes": modes, "ranges": ranges}
            self.order.append(name)
        assert b.i == len(b.d)


class Database:
    def __init__(self, db_dir=DB_DIR):
        desc = json.load(open(os.path.join(db_dir, "uemhc_rig_calibration_data.json"), encoding="utf-8"))
        self.neutral_name = desc["identity_model_name"]
        self.version = desc["version_identifier"]
        self.models = {}
        for name, rel in desc["expression_models"].items():
            self.models[name] = IdentityBlendModel(os.path.normpath(os.path.join(db_dir, rel)))
        self.genecode = GeneCode(os.path.normpath(os.path.join(db_dir, desc["genecode"])))
        self.neutral = self.models[self.neutral_name]

    def calibrate(self, neutral_params, lam=0.01, names=None):
        """RigCalibrationCore::CalibrateExpressionsAndSkinning with only the neutral fitted (State::Calibrate)."""
        names = names or [n for n in self.models if n != self.neutral_name]
        out = {n: np.zeros(self.models[n].num_params, np.float64) for n in names}
        for r, reg in enumerate(self.neutral.regions):
            gc = self.genecode.regions[reg["name"]]
            ns, ne = reg["range"]
            gs, ge = gc["ranges"][self.neutral_name]
            A = gc["modes"][:, gs:ge].T.astype(np.float64)  # rows = neutral params of the region
            b = neutral_params[ns:ne].astype(np.float64) - gc["mean"][gs:ge]
            x = np.linalg.solve(A.T @ A + lam * np.eye(A.shape[1]), A.T @ b)
            allw = gc["mean"].astype(np.float64) + gc["modes"].T.astype(np.float64) @ x
            for n in names:
                es, ee = gc["ranges"][n]
                rs, re = self.models[n].regions[r]["range"]
                out[n][rs:re] = allw[es:ee]
        return out

    def calibration_operator(self, name, lam=0.01):
        """Exact affine map neutral PCA weights -> expression params: params = c + M @ w (block diagonal per region)."""
        model = self.models[name]
        M = np.zeros((model.num_params, self.neutral.num_params))
        c = np.zeros(model.num_params)
        for r, reg in enumerate(self.neutral.regions):
            gc = self.genecode.regions[reg["name"]]
            ns, ne = reg["range"]
            gs, ge = gc["ranges"][self.neutral_name]
            es, ee = gc["ranges"][name]
            rs, re = model.regions[r]["range"]
            A = gc["modes"][:, gs:ge].T.astype(np.float64)
            P = np.linalg.solve(A.T @ A + lam * np.eye(A.shape[1]), A.T)  # G x n_r
            Ge = gc["modes"][:, es:ee].T.astype(np.float64)  # (ee-es) x G
            M[rs:re, ns:ne] = Ge @ P
            c[rs:re] = gc["mean"][es:ee] - Ge @ P @ gc["mean"][gs:ge]
        return c, M


def pca_weights_from_state(coeffs):
    """1397-float serialized patch state -> (1198 concatenated PCA weights, rigid params per patch)."""
    coeffs = np.asarray(coeffs, np.float64)
    n = int(round(coeffs[0]))
    i = 1
    w, rigid = [], []
    for _ in range(n):
        rigid.append(coeffs[i:i + 8].copy())
        m = int(round(coeffs[i + 8]))
        w.append(coeffs[i + 9:i + 9 + m])
        i += 9 + m
    return np.concatenate(w), np.array(rigid)


def decode_joint_deltas(m):
    """Expression model output (3 x 3J) -> (J, 9) in DNA attribute order tx ty tz rx ry rz sx sy sz (rotation in degrees)."""
    J = m.shape[1] // 3
    return np.concatenate([m[:, :J].T, m[:, J:2 * J].T, m[:, 2 * J:].T], axis=1)


class DnaArrays:
    """Reader for an ExportDnaArrays directory."""

    def __init__(self, d):
        self.dir = d
        self.info = json.load(open(os.path.join(d, "dna.json"), encoding="utf-8"))
        self.joint_names = self.info["joint_names"]
        self.raw_controls = self.info["raw_control_names"]
        self.J = len(self.joint_names)

    def arr(self, name, dtype):
        p = os.path.join(self.dir, name)
        return np.fromfile(p, dtype=dtype) if os.path.exists(p) else None

    def neutral(self):
        return self.arr("neutral_t.f32", np.float32).reshape(-1, 3), self.arr("neutral_r.f32", np.float32).reshape(-1, 3)

    def joint_matrix(self, lod=0):
        """Sparse joint behaviour as a dict of COO arrays (output row, input col, value) for LOD `lod`."""
        ins = self.arr("jg_inputs.u16", np.uint16)
        outs = self.arr("jg_outputs.u16", np.uint16)
        vals = self.arr("jg_values.f32", np.float32)
        rows, cols, v, grp = [], [], [], []
        for g, jg in enumerate(self.info["joint_groups"]):
            n_in, n_out = jg["n_in"], jg["n_out"]
            gi = ins[jg["off_in"]:jg["off_in"] + n_in].astype(np.int64)
            go = outs[jg["off_out"]:jg["off_out"] + n_out].astype(np.int64)
            gv = vals[jg["off_val"]:jg["off_val"] + jg["n_val"]].reshape(n_out, n_in)
            n_rows = jg["lods"][lod] if lod < len(jg["lods"]) else n_out
            gv = gv[:n_rows]
            go = go[:n_rows]
            rr, cc = np.meshgrid(go, gi, indexing="ij")
            rows.append(rr.ravel())
            cols.append(cc.ravel())
            v.append(gv.ravel())
            grp.append(np.full(rr.size, g, np.int32))
        return {"row": np.concatenate(rows), "col": np.concatenate(cols), "val": np.concatenate(v),
                "group": np.concatenate(grp), "n_rows": self.info["joint_rows"], "n_cols": self.info["joint_cols"]}

    def column(self, control_index, lod=0):
        """Joint deltas driven by one input column -> (J, 9)."""
        jm = self.joint_matrix(lod)
        sel = jm["col"] == control_index
        out = np.zeros(self.J * 9, np.float64)
        np.add.at(out, jm["row"][sel], jm["val"][sel])
        return out.reshape(self.J, 9)

    def mesh(self, i):
        return self.arr(f"mesh_{i}.f32", np.float32).reshape(-1, 3)

    def skin(self, i):
        n = self.arr(f"skin_{i}_n.u16", np.uint16)
        return n, self.arr(f"skin_{i}_j.u16", np.uint16), self.arr(f"skin_{i}_w.f32", np.float32)

    def psd(self):
        return self.arr("psd_rows.u16", np.uint16), self.arr("psd_cols.u16", np.uint16), self.arr("psd_values.f32", np.float32)
