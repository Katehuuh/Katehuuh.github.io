"""The script that bakes the face rig packs (Docs/RIG_ROUND.md): one mwh.rigpack step per face, run by the native game (Tools/run_native.ps1 with
mwh.scriptfile). Each pack is Content/MwhRig/Packs/<name>.mwhrig: the face's rig DNA without its blend shape deltas, and its blend shapes as
the engine's morph buffers for the face mesh's LOD 0.

  python -I Tools/rig/make_pack_script.py --out cmds.txt --cloud <rigs>/presets [--extra Walter=<face.dna>,...] [--legacy <folder of Bridge downloads> --legacy-names A,B]
"""
import argparse
import os


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", required=True)
    ap.add_argument("--cloud", required=True, help="a folder with <Preset>/face.dna per Creator preset")
    ap.add_argument("--extra", default="", help="Name=<face.dna> for a preset the cloud folder lacks (the Creator's own asset, exported)")
    ap.add_argument("--legacy", default="")
    ap.add_argument("--legacy-names", default="")
    ap.add_argument("--only", default="")
    a = ap.parse_args()
    steps = ["mwh.hud 0"]
    names = []
    for name in sorted(os.listdir(a.cloud)):
        dna = os.path.join(a.cloud, name, "face.dna")
        if os.path.exists(dna):
            names.append((name, dna))
    for item in [x for x in a.extra.split(",") if x]:
        name, path = item.split("=", 1)
        names.append((name, path))
    if a.only:
        wanted = set(a.only.split(","))
        names = [n for n in names if n[0] in wanted]
    for name, dna in names:
        steps.append(f"mwh.rigpack {name} {dna}")
    for name in [x for x in a.legacy_names.split(",") if x]:
        base = name.split("_(")[0]
        steps.append(f"mwh.rigpack {name} legacy:{os.path.join(a.legacy, base, base + '.dna')}")
    steps.append("mwh.quit")
    open(a.out, "w", encoding="utf-8").write("\n".join(steps))
    print(len(steps) - 2, "packs")


if __name__ == "__main__":
    main()
