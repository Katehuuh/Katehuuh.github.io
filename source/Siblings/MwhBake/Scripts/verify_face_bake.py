# Host-side verification of the face texture bake (plain Python 3 + numpy + Pillow, no Unreal).
#   python -I Scripts\verify_face_bake.py [--hf 0-152] [--res 2048] [--stats] [--tone-check]
# Checks every expected file against manifest.json (exists, bytes, sha256, PNG dimensions) and lists what is missing.
# --stats       per-map channel mean/std of the first two HF indices (is the albedo a neutral HF map or skin coloured?)
# --tone-check  compares tone_check/tone{A,B}_*.png (maps stored by the editor for two skin tones) with the raw download
import argparse
import hashlib
import json
import os
import sys

FACE = os.path.join(os.environ.get("MWH_CLOUD", os.path.join("Saved", "Cloud")), "face")
MAPS = ["Basecolor", "CM1", "CM2", "CM3", "Normal", "WM1", "WM2", "WM3", "Cavity"]


def parse(spec):
    out = []
    for p in spec.split(","):
        if "-" in p:
            a, b = p.split("-")
            out += range(int(a), int(b) + 1)
        elif p:
            out.append(int(p))
    return out


def sha(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for c in iter(lambda: f.read(1 << 20), b""):
            h.update(c)
    return h.hexdigest()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--hf", default="0-152")
    ap.add_argument("--res", type=int, default=2048)
    ap.add_argument("--stats", action="store_true")
    ap.add_argument("--tone-check", action="store_true")
    a = ap.parse_args()
    man = json.load(open(os.path.join(FACE, "manifest.json"), encoding="utf-8"))["entries"]
    rk = f"{a.res >> 10}k"
    ok, missing, bad, total = 0, [], [], 0
    for hf in parse(a.hf):
        for m in MAPS:
            p = os.path.join(FACE, f"hf_{hf:03d}", f"{m}_{rk}.png")
            e = man.get(f"{hf}/{m}/{a.res}")
            if not os.path.exists(p) or not e:
                missing.append(f"{hf}/{m}")
                continue
            if os.path.getsize(p) != e["bytes"] or sha(p) != e["sha256"] or e["width"] != a.res or e["height"] != a.res:
                bad.append(f"{hf}/{m}")
                continue
            ok += 1
            total += e["bytes"]
    print(json.dumps({"verified": ok, "missing": len(missing), "bad": bad, "bytes": total,
                      "missing_first": missing[:20]}, indent=1))

    if a.stats or a.tone_check:
        import numpy as np
        from PIL import Image

        def load(p):
            return np.asarray(Image.open(p).convert("RGB"), dtype=np.float32)

    if a.stats:
        for hf in parse(a.hf)[:2]:
            for m in MAPS:
                p = os.path.join(FACE, f"hf_{hf:03d}", f"{m}_{rk}.png")
                if os.path.exists(p):
                    im = Image.open(p)
                    x = load(p)
                    print(f"hf{hf:03d} {m:9s} mode={im.mode} size={im.size} mean={x.mean((0, 1)).round(1)} std={x.std((0, 1)).round(1)}")
        if len(parse(a.hf)) > 1:
            h0, h1 = parse(a.hf)[:2]
            for m in MAPS:
                p0 = os.path.join(FACE, f"hf_{h0:03d}", f"{m}_{rk}.png")
                p1 = os.path.join(FACE, f"hf_{h1:03d}", f"{m}_{rk}.png")
                if os.path.exists(p0) and os.path.exists(p1):
                    print(f"hf{h0} vs hf{h1} {m:9s} mean|diff|={np.abs(load(p0) - load(p1)).mean():.2f}")

    if a.tone_check:
        tc = os.path.join(FACE, "tone_check")
        rep = json.load(open(os.path.join(tc, "tone_check.json"), encoding="utf-8"))
        hf = rep["hf"]
        raw = {m: load(os.path.join(FACE, f"hf_{hf:03d}", f"{m}_{rk}.png")) for m in ("Basecolor", "Normal")}
        for m in ("Basecolor", "Normal"):
            A, B = load(os.path.join(tc, f"toneA_{m}.png")), load(os.path.join(tc, f"toneB_{m}.png"))
            print(f"{m:9s} storedA vs storedB mean|diff|={np.abs(A - B).mean():.3f} max={np.abs(A - B).max():.0f} | "
                  f"storedA vs raw mean|diff|={np.abs(A - raw[m]).mean():.3f} | storedB vs raw mean|diff|={np.abs(B - raw[m]).mean():.3f} | "
                  f"meanA={A.mean((0, 1)).round(1)} meanB={B.mean((0, 1)).round(1)} meanRaw={raw[m].mean((0, 1)).round(1)}")


if __name__ == "__main__":
    sys.exit(main())
