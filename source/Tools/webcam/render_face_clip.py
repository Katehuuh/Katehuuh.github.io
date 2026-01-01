"""Records a preset playing a face clip at a framing (by default Face ROM with the whole body framed, 1280 x 720): the ground truth for
the face at body distance (Docs/CYCLE4.md, Face details). The clip is held at its start first (a neutral lead), then plays;
Tools/webcam/clip_start.py finds the frame where it starts. The recorder is render_clip.py's. Heavy: one at a time (Tools/heavy_lock.ps1).
  python -I Tools/webcam/render_face_clip.py <pub> <out> [--lead-wait 20] [--seconds 66] [--preset Kelvin] [--framing far] [--clip FaceROM]"""
import argparse, base64, json, sys
from pathlib import Path
from urllib.parse import quote
sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "ux")); sys.path.insert(0, str(Path(__file__).resolve().parent))
from drive import Session
from render_clip import START
ap = argparse.ArgumentParser(); ap.add_argument("pub"); ap.add_argument("out")
ap.add_argument("--lead-wait", type=int, default=20); ap.add_argument("--seconds", type=float, default=66)
ap.add_argument("--preset", default="Kelvin"); ap.add_argument("--framing", default="far"); ap.add_argument("--clip", default="FaceROM")
a = ap.parse_args(); out = Path(a.out); out.mkdir(parents=True, exist_ok=True)
steps = [f"preset {a.preset}", "wait 3", "body", "preview", "wait 30", f"framing {a.framing}", "exec mwh.Trace.Bones 1", f"clip {a.clip} 0",
         "wait 2", f"framing {a.framing}", "hud 0", f"wait {a.lead_wait}", f"clip {a.clip}", "wait %d" % int(a.seconds + 20), "done"]
q = "keep=0&harness=1&mwhrun=" + quote(",".join(steps), safe="")
with Session(a.pub, out, query=q, viewport="1280x720", tag="render") as s:
    if not s.wait_marker(r"UE_RUN MWH_BONES", 600): print("no clip"); sys.exit(1)
    s.sleep(8.0)
    size = s.page.evaluate(START, a.seconds)
    rec = s.page.evaluate("() => window.__rec")
    (out / "clip.webm").write_bytes(base64.b64decode(rec["b64"]))
    (out / "rec.json").write_text(json.dumps({"t0": rec["t0"], "t1": rec["t1"], "bytes": size}), encoding="utf-8")
    (out / "console.log").write_text("\n".join(x for _, _, x in s.lines), encoding="utf-8")
print("recorded", size)

