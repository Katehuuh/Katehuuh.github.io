"""The plans of the patch gate (Docs/CYCLE7.md, "Tissue and clipping"): every top alone, every bottom alone and every top with every bottom, per body, at rest
(front and back), in the Idle, the Walk, the Run and held poses of the Body ROM, the skin in flat green (mwh.Debug.SkinKey 1).

  python -I Tools/garments/mk_patch_gate.py <name> <out folder> [--bodies viv,ada,heavy,big] [--sets all|singles|"Shirt;Shirt+Slacks;..."] [--extra "mwh.exec ...;;mwh.exec ..."]
      [--views round|one] [--count]
      writes <name>_<body>.txt (native: Tools\\run_native.ps1 -Cmds "mwh.scriptfile <file>" -ResX 2560 -ResY 1440 -ExtraArgs "-UseFixedTimeStep -FPS=60")
      and <name>_<body>.json (the same lines as JSON, without the console's "mwh.", for a page: ?mwhrun=)
  then: python -I Tools/garments/patch_gate.py <out.json> "<shots>/<name>_*.png" --boxes <folder>
  --count: no frame is written; the game counts the patches itself (mwh.Debug.PatchCount 1, MwhPatchCount.cpp, the same rules), natively and on a page of any
  configuration. Then: python -I Tools/garments/patch_lines.py <log or lines.json> [...] --frames <the number the plan says>

Bodies: viv (the preset Vivian_(blue_hair): short and slim), ada (the preset Ada: average), heavy (Ada's face on f_med_ovw), man (the preset Cooper on m_med_nrw), big (Ada with the bust at 122 cm).
Frames are named <name>_<body>_<set>_<clip><view>_NNNN.

--views round (the default): a garment alone is seen from four sides in every clip (the quarter views 55, 125, 235 and 305 degrees; at rest the front, the back and both
sides; a held pose from the front and the back), 80 frames; garments worn together from two (front right, back left; a held pose from the front), 40 frames: a small patch
shows from one side only (the hip under a hem, the fold of an armpit from behind). --views one: cycle 7's first gate, one view per clip, 24 frames per set."""
import sys, json, argparse

TOPS = ["Crewneckt", "Shirt", "Hoodie", "Sweater", "SwingDress", "BellBlouse"]
BOTTOMS = ["Cargopants", "Jeans", "Slacks", "Shorts", "Yogapants", "FlaredSkirt", "PleatedSkirt", "PalazzoTrousers"]
# (worn over the rest: each over one top and one bottom)
OUTERS = ["WoolCoat+Crewneckt+Jeans", "HoodedCape+Crewneckt+Jeans"]
# (never worn together: MwhWardrobe::Excludes)
APART = {"SwingDress+FlaredSkirt", "SwingDress+PleatedSkirt", "SwingDress+PalazzoTrousers"}
BODIES = {
    "viv": ["mwh.preset Vivian_(blue_hair)", "mwh.wait 4"],
    "ada": ["mwh.preset Ada", "mwh.wait 2"],
    "heavy": ["mwh.preset Ada", "mwh.wait 2", "@body", "mwh.bodytype f_med_ovw", "mwh.wait 6"],
    "man": ["mwh.preset Cooper", "mwh.wait 4", "@body", "mwh.bodytype m_med_nrw", "mwh.wait 6"],
    "big": ["mwh.preset Ada", "mwh.wait 2", "@body", "mwh.bodyset Chest 122 1", "mwh.wait 5"],
}
# the Body ROM's held poses (s): a side bend, the arms out, a twist, the forward bend, the arms overhead, a squat, the twists
ROM = [1.5, 6.0, 9.5, 14.5, 17.0, 20.5, 24.5, 26.5]
# the view: round the pelvis as posed, 90 the front, 270 the back, 520 cm away at the 30-degree lens (the garments whole in the picture)
VIEW = "mwh.frame bone pelvis %d 520"

p = argparse.ArgumentParser()
p.add_argument("name"); p.add_argument("out")
p.add_argument("--bodies", default="viv,ada,heavy,big"); p.add_argument("--sets", default="all"); p.add_argument("--extra", default="")
p.add_argument("--views", default="round", choices=["round", "one"]); p.add_argument("--count", action="store_true")
a = p.parse_args()
if a.sets == "all":
    sets = TOPS + BOTTOMS + [t + "+" + b for t in TOPS for b in BOTTOMS if t + "+" + b not in APART] + OUTERS
elif a.sets == "singles":
    sets = TOPS + BOTTOMS
else:
    sets = [s for s in a.sets.split(";") if s]
for body in a.bodies.split(","):
    L = ["mwh.hud 0"]
    setup = BODIES[body]
    L += [x for x in setup[:setup.index("@body")]] if "@body" in setup else list(setup)
    L += ["mwh.body", "mwh.wait 4", "mwh.preview", "mwh.wait 6"]
    if "@body" in setup:
        L += setup[setup.index("@body") + 1:]
    L += [e for e in a.extra.split(";;") if e]
    L += ["mwh.exec mwh.Debug.SkinKey 1"] + (["mwh.exec mwh.Debug.PatchCount 1"] if a.count else [])
    for s in sets:
        tag = "%s_%s_%s" % (a.name, body, s.replace("+", "-"))
        L += ["mwh.outfit none", "mwh.wait 1"]
        for g in s.split("+"):
            L += ["mwh.outfit " + g, "mwh.wait 3"]
        L += ["mwh.wait 2", "mwh.clip none", "mwh.wait 1.2"]
        if a.views == "round":
            alone = "+" not in s
            rest = [90, 270, 0, 180] if alone else [90, 270]
            quarter = [55, 125, 235, 305] if alone else [125, 305]
            for v in rest:
                L += [VIEW % v, "mwh.wait 0.5", "mwh.record %s_restv%03d 0.05 3" % (tag, v)]
            for clip, wait, seconds, every in (("Idle", 1.2, 1.0, 20), ("Walk", 0.8, 1.0, 10), ("Run", 0.8, 0.7, 7)):
                L += ["mwh.clip %s" % clip, "mwh.wait 0.3"]
                for k, v in enumerate(quarter):
                    L += [VIEW % v, "mwh.wait %s" % (wait if k == 0 else 0.6), "mwh.record %s_%sv%03d %s %d %s" % (tag, clip, v, seconds, every, clip)]
            for t in ROM:
                L += ["mwh.clip BodyROM %s" % t, "mwh.wait 0.3"]
                for v in ([90, 270] if alone else [90]):
                    L += [VIEW % v, "mwh.wait 0.8", "mwh.record %s_Rom%sv%03d 0.05 3" % (tag, str(t).replace(".", "p"), v)]
            continue
        L += [VIEW % 90, "mwh.wait 0.5", "mwh.record %s_restF 0.05 3" % tag, VIEW % 270, "mwh.wait 0.5", "mwh.record %s_restB 0.05 3" % tag]
        L += ["mwh.clip Idle", "mwh.wait 0.3", VIEW % 125, "mwh.wait 1.2", "mwh.record %s_IdleR 2.0 60 Idle" % tag]
        L += ["mwh.clip Walk", "mwh.wait 0.3", VIEW % 55, "mwh.wait 0.8", "mwh.record %s_WalkL 1.0 10 Walk" % tag]
        L += ["mwh.clip Run", "mwh.wait 0.3", VIEW % 270, "mwh.wait 0.8", "mwh.record %s_RunB 0.7 7 Run" % tag]
        for t in ROM:
            L += ["mwh.clip BodyROM %s" % t, "mwh.wait 0.3", VIEW % 90, "mwh.wait 0.8", "mwh.record %s_Rom%s 0.05 3" % (tag, str(t).replace(".", "p"))]
    L += ["mwh.exec mwh.Debug.SkinKey 0", "mwh.done"]
    open("%s/%s_%s.txt" % (a.out, a.name, body), "w").write("\n".join(L + ["mwh.quit"]) + "\n")
    json.dump({"runs": [{"name": "%s_%s" % (a.name, body), "timeout": 3000, "lines": [x[4:] if x.startswith("mwh.") else x for x in L]}]}, open("%s/%s_%s.json" % (a.out, a.name, body), "w"), indent=0)
    frames = sum(max(1, int(float(x.split()[2]) * 60 / int(x.split()[3]) + 0.5)) for x in L if x.startswith("mwh.record "))
    print(body, len(sets), "sets", len(L), "lines", frames, "frames")
