"""Writes the mwh.* script that bakes the poses the legacy garments' pose correctives are made in (Docs/CYCLE1.md, "Armholes and gates"; first for the weights fitted to poses, Docs/CONTENT_ROUND.md, "Sleeves round"): the body in the idle pose, at
the range-of-motion clip's instants (arms forward, a shrug, overhead, to the sides, twisted) and at instants of the Run and the Walk, each added to the set
(mwh.outfitposes add), then written to Content/MwhRig/OutfitPoses.bin (mwh.outfitposes save).
  python -I Tools/garments/bake_poses.py <out script> [--body f_med_nrw]
  Tools\run_native.ps1 -Cmds "mwh.scriptfile <out script>"
The file is a loose content file of the stage (Content/MwhRig): after a bake, Tools/stage_add_files.py puts it into an existing stage."""
import sys

# (the instants between the clip's held poses too, where the arms sweep up, down and out: the garments' pose correctives are blended between these by where the upper arm points)
ROM_SECONDS = (4, 6, 14, 14.5, 15, 15.5, 16, 17, 18, 19, 20, 20.5, 21, 21.5, 22, 23, 24, 25, 26, 27, 28)
CLIPS = (("Run", (0.15, 0.45, 0.75)), ("Walk", (0.25, 0.75)))


def main(argv):
    out = argv[0]
    body = argv[argv.index("--body") + 1] if "--body" in argv else "f_med_nrw"
    c = ["mwh.hud 0", "mwh.body", "mwh.wait 8", "mwh.bodytype " + body, "mwh.wait 7", "mwh.anim idle", "mwh.wait 2", "mwh.outfitposes add idle"]
    for s in ROM_SECONDS:
        c += ["mwh.anim range_of_motion %g" % s, "mwh.wait 1", "mwh.outfitposes add rom%g" % s]
    c += ["mwh.anim none", "mwh.preview"]
    for clip, times in CLIPS:
        for t in times:
            c += ["mwh.clip %s %s" % (clip, t), "mwh.wait 1", "mwh.outfitposes add %s%s" % (clip, t)]
    c += ["mwh.outfitposes save", "mwh.quit"]
    open(out, "w").write("\n".join(c))
    print(out, len(c), "steps")


if __name__ == "__main__":
    main(sys.argv[1:])
