"""Writes Content/MwhWebcam/webcam_tables.json: the numbers of Epic's realtime face solver that are source code, not model weights,
read from the installed engine's MetaHuman plugin sources (the engine is the only input; nothing is typed in by hand):

  gui_names      the solver's 174 outputs, in the model's order (HyprsenseRealtimeNode.cpp SolverControlNames; checked to be the
                 same list, in the same order, as GuiToRawControlsUtils.cpp DefaultGuiNames)
  raw_names      the 251 raw rig controls (CTRL_expressions_*), in GuiToRawControlsUtils.cpp's order
  gui_ranges     per GUI control the range its mapping clamps to
  gui_defaults   per GUI control the value used when the solver gives none
  mappings       [gui index, raw index, from, to, slope, cut]: raw[o] += slope * gui[i] + cut, where from <= gui[i] < to (the ends clamp)
  calibration    the raw controls Epic's neutral-frame calibration changes (MetaHumanRealtimeCalibration.cpp DefaultProperties)
  rolling        raw control -> frames of Epic's default rolling average (MetaHumanRealtimeSmoothing.cpp, the default branch)
  one_euro       raw control -> [slope, min cutoff] of Epic's default One Euro filter (the same)
  fixed          raw controls the solver does not output and Epic sets to a constant (HyprsenseRealtimeNode.cpp, after ConvertGuiToRawControls)

Usage: python -I Tools/webcam/make_tables.py --engine <engine root> --out <json file>
"""
import argparse
import json
import re
from pathlib import Path


def block(text, start_pat, open_ch="{", close_ch="};"):
    m = re.search(start_pat, text)
    if not m:
        raise SystemExit(f"not found: {start_pat}")
    i = text.index(open_ch, m.end() - 1)
    j = text.index(close_ch, i)
    return text[i + 1:j]


def strings(body):
    return re.findall(r'"([^"]+)"', body)


def numbers(body):
    return [float(x) for x in re.findall(r"-?\d+\.?\d*(?:e-?\d+)?", body)]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--engine", required=True)
    ap.add_argument("--out", required=True)
    args = ap.parse_args()
    plug = Path(args.engine) / "Engine/Plugins/MetaHuman/MetaHumanCoreTechLib/Source"
    gui = (plug / "MetaHumanCoreTech/Private/GuiToRawControlsUtils.cpp").read_text(encoding="utf-8")
    node = (plug / "MetaHumanPipelineCore/Private/Nodes/HyprsenseRealtimeNode.cpp").read_text(encoding="utf-8")
    smooth = (plug / "MetaHumanCoreTech/Private/MetaHumanRealtimeSmoothing.cpp").read_text(encoding="utf-8")
    calib = (plug / "MetaHumanCoreTech/Private/MetaHumanRealtimeCalibration.cpp").read_text(encoding="utf-8")

    gui_names = strings(block(gui, r"DefaultGuiNames\s*=\s*\{"))
    raw_names = strings(block(gui, r"DefaultRawControlNames\s*=\s*\{"))
    solver_names = strings(block(node, r"SolverControlNames\s*=\s*\{"))
    assert len(gui_names) == 174 and len(raw_names) == 251, (len(gui_names), len(raw_names))
    assert solver_names == gui_names, "the solver's output order differs from the GUI control list"

    maps = []
    for m in re.finditer(r"\{\s*(\d+)\s*,\s*(\d+)\s*,\s*(-?[\d.]+)f\s*,\s*(-?[\d.]+)f\s*,\s*(-?[\d.]+)f\s*,\s*(-?[\d.]+)f\s*\}",
                         block(gui, r"GuiToRawMappings\s*=\s*\{")):
        maps.append([int(m.group(1)), int(m.group(2)), float(m.group(3)), float(m.group(4)), float(m.group(5)), float(m.group(6))])
    ranges = [[float(a), float(b)] for a, b in re.findall(r"\{\s*(-?[\d.]+)\s*,\s*(-?[\d.]+)\s*\}", block(gui, r"GuiControlRanges\s*=\s*\{"))]
    defaults = numbers(block(gui, r"DefaultGuiValues\s*\{", "{", "};"))
    assert len(ranges) == 174 and len(defaults) == 174, (len(ranges), len(defaults))

    # the default branch of the smoothing tables is the first '#if 1' one
    first = smooth[:smooth.index("#else")]
    rolling = {k: int(v) for k, v in re.findall(r'\{\s*"([^"]+)"\s*,\s*(\d+)\s*\}', block(first, r"DefaultRollingAverage\s*=\s*\{"))}
    euro = {k: [float(a), float(b)] for k, a, b in re.findall(r'\{\s*"([^"]+)"\s*,\s*\{\s*([\d.]+)\s*,\s*([\d.]+)\s*\}\s*\}',
                                                            block(first, r"DefaultOneEuro\s*=\s*\{"))}
    cal = strings(block(calib, r"DefaultProperties\s*=\s*\{"))
    fixed = {}
    for k, v in re.findall(r'AnimationData\["([^"]+)"\]\s*=\s*([\d.]+)\s*;', node):
        fixed[k] = float(v)
    for table in (rolling, euro, fixed):
        for k in table:
            assert k in raw_names, k
    for k in cal:
        assert k in raw_names, k

    out = {"source": "Epic's MetaHuman plugin (MetaHumanCoreTech, MetaHumanPipelineCore), read from the installed engine",
           "gui_names": gui_names, "raw_names": raw_names, "gui_ranges": ranges, "gui_defaults": defaults, "mappings": maps,
           "calibration": cal, "rolling": rolling, "one_euro": euro, "fixed": fixed}
    Path(args.out).parent.mkdir(parents=True, exist_ok=True)
    Path(args.out).write_text(json.dumps(out, separators=(",", ":")), encoding="utf-8")
    print(f"gui {len(gui_names)} raw {len(raw_names)} mappings {len(maps)} calibration {len(cal)} rolling {len(rolling)} one_euro {len(euro)} fixed {fixed}")


if __name__ == "__main__":
    main()
