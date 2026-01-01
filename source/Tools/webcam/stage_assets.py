"""Makes Content/MwhWebcam: the files the Rig & Animate panel's Webcam fetches when a visitor turns it on (Docs/WEBCAM_ROUND.md).

  Epic's three realtime face networks, as ONNX files, from the engine's own MetaHumanCoreTech content (each .uasset is an NNEModelData:
  the bytes 05 00 00 00 "onnx" 00, a 64-bit length, then the ONNX file itself)
  onnxruntime-web (MIT) from its npm package's dist folder: both WebGPU builds (JSPI where the browser has it, asyncify otherwise)
  Web/mwh-webcam.mjs, webcam_tables.json (Tools/webcam/make_tables.py), webcam_assets.json (the sizes the page's progress bar needs)
  CREDITS.txt (the networks were trained from NVIDIA TAO pretrained weights, CC BY 4.0; onnxruntime-web is MIT)
  With --mediapipe and --mp-models, mp/: Full body's trackers (Docs/MOCAP_ROUND.md), Google's MediaPipe Tasks Vision (Apache-2.0): the library,
  its module wasm, the Pose Landmarker (full) and Hand Landmarker models, its LICENSE and NOTICE
  Not made here: the tongue's network, which Tools/webcam/tongue_net.py install puts into the folder afterwards. When it is there already, its
  files stay listed and credited; `tongue_net.py check` tells whether the folder is complete

The folder is generated (git-ignored) and staged as loose files (MetaWebHuman.Build.cs): the page reads them only after the visitor has
chosen the webcam, so no byte of it is in the first view.

Usage: python -I Tools/webcam/stage_assets.py --engine <engine root> --ort <onnxruntime-web package dist folder> --out Content/MwhWebcam
       [--mediapipe <@mediapipe/tasks-vision package folder> --mp-models <folder with pose_landmarker_full.task, hand_landmarker.task>]
"""
import argparse
import json
import shutil
import struct
import subprocess
import sys
from pathlib import Path

MODELS = [("GenericTracker/FaceDetector", "FaceDetector"), ("RealtimeMono/HeadPoseTracker", "HeadPoseTracker"), ("RealtimeMono/GenericRigSolver", "GenericRigSolver")]
ORT_FILES = ["ort.webgpu.min.mjs", "ort.jspi.min.mjs", "ort-wasm-simd-threaded.asyncify.mjs", "ort-wasm-simd-threaded.asyncify.wasm",
             "ort-wasm-simd-threaded.jspi.mjs", "ort-wasm-simd-threaded.jspi.wasm"]
TONGUE_FILES = ["TongueNet.onnx", "TongueNet.q8", "TongueClip.onnx"]   # (tongue_net.py's two, tongue_clip.py's one)


def onnx_of(uasset: Path) -> bytes:
    data = uasset.read_bytes()
    marker = data.find(b"\x05\x00\x00\x00onnx\x00")
    if marker < 0:
        raise SystemExit(f"{uasset}: no onnx marker")
    i = marker + 9
    (n,) = struct.unpack_from("<q", data, i)
    blob = data[i + 8:i + 8 + n]
    if len(blob) != n:
        raise SystemExit(f"{uasset}: truncated")
    return blob


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--engine", required=True)
    ap.add_argument("--ort", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--mediapipe")
    ap.add_argument("--mp-models")
    args = ap.parse_args()
    here = Path(__file__).resolve().parent
    root = here.parent.parent
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    content = Path(args.engine) / "Engine/Plugins/MetaHuman/MetaHumanCoreTechLib/Content"
    sizes = {}
    for rel, name in MODELS:
        blob = onnx_of(content / (rel + ".uasset"))
        (out / (name + ".onnx")).write_bytes(blob)
        sizes[name + ".onnx"] = len(blob)
    for f in ORT_FILES:
        shutil.copyfile(Path(args.ort) / f, out / f)
        sizes[f] = (out / f).stat().st_size
    if args.mediapipe:
        (out / "mp").mkdir(exist_ok=True)
        pkg, models = Path(args.mediapipe), Path(args.mp_models)
        for src, name in [(pkg / "vision_bundle.mjs", "vision_bundle.mjs"), (pkg / "wasm/vision_wasm_module_internal.js", "vision_wasm_module_internal.js"),
                          (pkg / "wasm/vision_wasm_module_internal.wasm", "vision_wasm_module_internal.wasm"), (models / "pose_landmarker_full.task", "pose_landmarker_full.task"),
                          (models / "hand_landmarker.task", "hand_landmarker.task"), (pkg / "LICENSE", "LICENSE"), (pkg / "NOTICE", "NOTICE")]:
            shutil.copyfile(src, out / "mp" / name)
            sizes["mp/" + name] = (out / "mp" / name).stat().st_size
    shutil.copyfile(root / "Web/mwh-webcam.mjs", out / "mwh-webcam.mjs")
    subprocess.check_call([sys.executable, "-I", str(here / "make_tables.py"), "--engine", args.engine, "--out", str(out / "webcam_tables.json")])
    # (the tongue's network comes from a step of its own: what that step left in the folder stays listed and credited, whichever of the two ran last.
    # Without its lines the page would start with no tongue and no error)
    old = out / "CREDITS.txt"
    credits = [s for s in old.read_text(encoding="utf-8").splitlines(True) if s.startswith("Tongue:")] if old.exists() else []
    tongue = [n for n in TONGUE_FILES if (out / n).is_file()]
    for n in tongue:
        sizes[n] = (out / n).stat().st_size
    (out / "webcam_assets.json").write_text(json.dumps({"sizes": sizes}, indent=1), encoding="utf-8")
    (out / "CREDITS.txt").write_text(
        "Webcam: Epic's MetaHuman Animator realtime face solver networks (MetaHumanCoreTech), run with onnxruntime-web.\n"
        "The networks were trained from NVIDIA TAO Pretrained Classification Model Weights, CC BY 4.0 (https://creativecommons.org/licenses/by/4.0/).\n"
        "onnxruntime-web: MIT licence, Microsoft Corporation.\n"
        + ("Full body: Google's MediaPipe Tasks Vision (Pose Landmarker, Hand Landmarker; the library and its models), Apache License 2.0 "
           "(mp/LICENSE, mp/NOTICE).\n" if args.mediapipe else "") + ("".join(credits) if tongue else ""), encoding="utf-8")
    print({k: round(v / 1e6, 1) for k, v in sizes.items()})
    if not tongue:
        print("NO TONGUE NETWORK in", out, "yet: python -I Tools/webcam/tongue_net.py install <folder> <this folder>")
    elif not credits:
        raise SystemExit(f"{', '.join(tongue)}: in the folder without a credit in CREDITS.txt: run Tools/webcam/tongue_net.py install again")


if __name__ == "__main__":
    main()
