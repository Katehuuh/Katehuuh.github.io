"""In-game accuracy against the recorded clip by kind of arm direction (Docs/CYCLE4.md, Tracking): toward the camera (the truth's upper arm or
forearm more than 0.4 forward), away (more than 0.4 back), across; plus the trunk. Same matching as Tools/webcam/mocap_accuracy.py.
Usage: gt_categories.py <render>/bones.txt <run>/console.log"""
import sys, numpy as np
sys.path.insert(0, __import__("os").path.dirname(__import__("os").path.abspath(__file__)))
import mocap_accuracy as M
truth = open(sys.argv[1], encoding="utf-8", errors="replace").read().splitlines()
a = next(i for i, x in enumerate(truth) if "MWH_REC_START" in x); b = next(i for i, x in enumerate(truth) if "MWH_REC_END" in x)
gt, gd = M.parse(truth[a:b], False); gt -= gt[0]; period = gt[-1]
mt, md = M.parse(open(sys.argv[2], encoding="utf-8", errors="replace").read().splitlines(), True); mt -= mt[0]
def truth_at(t):
    k = np.searchsorted(gt, np.mod(t, period)); return gd[np.clip(k, 0, len(gt) - 1)]
off = min((np.nanmean(M.angles(md[:, :8], truth_at(mt + o)[:, :8])), o) for o in np.arange(0, period, 1 / 60))[1]
g = truth_at(mt + off)
e = M.angles(md, g)
arms = slice(0, 4); ga = g[:, arms]
toward, away = ga[..., 1] > 0.4, ga[..., 1] < -0.4
ea = e[:, arms]
print("offset %.2f frames %d | arms all %.1f toward %.1f (n=%d) away %.1f (n=%d) across %.1f | legs %.1f trunk %.1f | all 8 limbs %.1f" % (off, len(mt),
      np.nanmean(ea), np.nanmean(ea[toward]), toward.sum(), np.nanmean(ea[away]), away.sum(), np.nanmean(ea[~toward & ~away]), np.nanmean(e[:, 4:8]), np.nanmean(e[:, 8]), np.nanmean(e[:, :8])))
