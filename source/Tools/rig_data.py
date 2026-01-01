"""Copies the shipping face-rig model into the project as loose files the game reads on demand (Content/MwhRig/Model).

The model (see the model folder's README_MODEL.md) predicts the joint behaviour of the MetaHuman cloud auto-rig (JointsOnly)
from a face state. Two of its files are larger than a delivery file may be (95 MiB), so they are cut where a reader can use
the pieces on their own:

  rig_vq_coef.bin        -> rig_vq_coef.pNN.bin  at block boundaries (part 0 holds the header and the block table)
  hf_offsets_i16row.bin  -> hf_offsets_i16row.pNN.bin  at chunk boundaries (one chunk per high-frequency index)

mwh_rig_files.json lists the parts (which blocks and which chunks each holds). Every other shipping file is copied as is.
Standard library only; safe under python -I.

Usage: python -I Tools/rig_data.py --model <model folder> [--out <project>/Content/MwhRig/Model] [--part-mib 95]
"""
import argparse
import hashlib
import json
import os
import shutil
import struct
import sys

SHIPPING = ["manifest.json", "manifest_vq.json", "layout_jg_inputs_u16.bin", "layout_jg_outputs_u16.bin",
            "layout_jg_joints_u16.bin", "rig_entries_u32.bin", "rig_vq_intercept_f32.bin", "rig_vq_steps_f32.bin"]


def sha1(path):
    h = hashlib.sha1()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 22), b""):
            h.update(chunk)
    return h.hexdigest()


def split_coef(src, out_dir, limit, report):
    with open(src, "rb") as f:
        head = f.read(16)
        magic, version, blocks, planes = head[:4], *struct.unpack("<III", head[4:16])
        if magic != b"MWHQ" or version != 2:
            raise SystemExit(f"{src}: not a MWHQ v2 file")
        table = [struct.unpack("<" + "Q" * (1 + planes), f.read(8 * (1 + planes))) for _ in range(blocks)]
        header_bytes = 16 + blocks * 8 * (1 + planes)
        sizes = [sum(row[1:]) for row in table]
        if header_bytes + max(sizes) > limit:
            raise SystemExit("a single block is larger than a part")
        parts, cur, cur_bytes = [], [], header_bytes
        for b, s in enumerate(sizes):
            if cur and cur_bytes + s > limit:
                parts.append(cur)
                cur, cur_bytes = [], 0
            cur.append(b)
            cur_bytes += s
        parts.append(cur)
        f.seek(0)
        listed = []
        for i, blist in enumerate(parts):
            name = f"rig_vq_coef.p{i:02d}.bin"
            nbytes = (header_bytes if i == 0 else 0) + sum(sizes[b] for b in blist)
            with open(os.path.join(out_dir, name), "wb") as o:
                remaining = nbytes
                while remaining:
                    buf = f.read(min(remaining, 1 << 22))
                    o.write(buf)
                    remaining -= len(buf)
            listed.append({"file": name, "first_block": blist[0], "blocks": len(blist), "bytes": nbytes})
        if f.read(1):
            raise SystemExit("rig_vq_coef.bin has bytes after its last block")
    report["coef"] = {"header_bytes": header_bytes, "blocks": blocks, "planes": planes, "parts": listed}
    return listed


def split_hf(src, out_dir, chunk_bytes, count, limit, report):
    if os.path.getsize(src) != chunk_bytes * count:
        raise SystemExit(f"{src}: {os.path.getsize(src)} bytes, expected {count} chunks of {chunk_bytes}")
    per_part = max(1, limit // chunk_bytes)
    listed = []
    with open(src, "rb") as f:
        for i, first in enumerate(range(0, count, per_part)):
            n = min(per_part, count - first)
            name = f"hf_offsets_i16row.p{i:02d}.bin"
            with open(os.path.join(out_dir, name), "wb") as o:
                for _ in range(n):
                    o.write(f.read(chunk_bytes))
            listed.append({"file": name, "first_chunk": first, "chunks": n, "bytes": n * chunk_bytes})
    report["hf"] = {"chunk_bytes": chunk_bytes, "chunks": count, "parts": listed}
    return listed


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--model", required=True)
    ap.add_argument("--out", default=os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "Content", "MwhRig", "Model"))
    ap.add_argument("--part-mib", type=float, default=95.0)
    a = ap.parse_args()
    out = os.path.abspath(a.out)
    limit = int(a.part_mib * 1024 * 1024)
    vq = json.load(open(os.path.join(a.model, "manifest_vq.json"), encoding="utf-8"))
    man = json.load(open(os.path.join(a.model, "manifest.json"), encoding="utf-8"))
    if vq.get("status") != "shipping":
        raise SystemExit("manifest_vq.json is not the shipping variant")
    if os.path.isdir(out):
        shutil.rmtree(out)
    os.makedirs(out)
    report = {"format": "mwh-rig-files/1", "variant": vq["variant"], "entries": man["entries"],
              "hf_scale_rows": vq["hf_scale_rows"], "hf_count": vq["hf_count"], "files": {}}
    for name in SHIPPING:
        shutil.copyfile(os.path.join(a.model, name), os.path.join(out, name))
    split_coef(os.path.join(a.model, "rig_vq_coef.bin"), out, limit, report)
    chunk = vq["hf_scale_rows"] * 4 + man["entries"] * 2
    split_hf(os.path.join(a.model, "hf_offsets_i16row.bin"), out, chunk, vq["hf_count"], limit, report)
    for name in sorted(os.listdir(out)):
        p = os.path.join(out, name)
        report["files"][name] = {"bytes": os.path.getsize(p), "sha1": sha1(p)}
        if os.path.getsize(p) > limit:
            raise SystemExit(f"{name} is larger than a part")
    with open(os.path.join(out, "mwh_rig_files.json"), "w", encoding="utf-8") as f:
        json.dump(report, f, indent=1)
    total = sum(v["bytes"] for v in report["files"].values())
    print(f"rig model -> {out}: {len(report['files'])} files, {total / 1048576:.1f} MiB, largest "
          f"{max(v['bytes'] for v in report['files'].values()) / 1048576:.1f} MiB")
    return 0


if __name__ == "__main__":
    sys.exit(main())
