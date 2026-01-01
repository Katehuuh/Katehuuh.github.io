"""Records a preset's face while the webcam module plays its test poses (?mwhcam_script: the mouth, the jaw and the tongue from a seeded
sequence, each pose logged as a SCRIPT line with its start on the page's clock): our own characters with known tongue controls, the rendered
half of the tongue model's training data (Docs/CYCLE6.md, Webcam tongue and lips). Chrome's FAKE camera feeds the module a face (the poses
replace what it solves); muted, off-screen, its own profile (deleted afterwards), served on the given port. Heavy: one at a
time (Tools/heavy_lock.ps1).
  python -I Tools/webcam/render_tongue.py <pub> <out> --video <face clip .y4m> [--preset Ada] [--env Studio] [--seed 1] [--hold 700]
         [--seconds 90] [--framing face] [--port 8808] [--viewport 1280x720]
With --live the face is the solver's (the module's trace on: its F lines), to set the character's lips against the camera's.
Writes <out>/clip.webm, rec.json (the recording's start and end on the page's clock), console.log (the SCRIPT or F lines)."""
import argparse, base64, json, sys
from pathlib import Path
from urllib.parse import quote
sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "ux")); sys.path.insert(0, str(Path(__file__).resolve().parent))
import drive
from render_clip import START

ap = argparse.ArgumentParser(); ap.add_argument("pub"); ap.add_argument("out"); ap.add_argument("--video", required=True)
ap.add_argument("--preset", default="Ada"); ap.add_argument("--env", default="Studio"); ap.add_argument("--seed", type=int, default=1)
ap.add_argument("--hold", type=int, default=700); ap.add_argument("--seconds", type=float, default=90); ap.add_argument("--framing", default="face")
ap.add_argument("--port", type=int, default=8808); ap.add_argument("--viewport", default="1280x720")
ap.add_argument("--live", action="store_true", help="the solver's face, not the test poses (with the trace: the lips against the camera's)"); ap.add_argument("--query", default="")
ap.add_argument("--fps-seconds", type=int, default=0, help="the game's frame rate measured that long while it records (UE_RUN MWH_FPS)")
a = ap.parse_args(); out = Path(a.out); out.mkdir(parents=True, exist_ok=True)
drive.free_port = lambda: a.port   # (the test copies are served on the ports set aside for them)
steps = [f"preset {a.preset}", "wait 3", "body", "preview", "wait 30", f"framing {a.framing}", f"env {a.env}", "webcam preview 0", "webcam on",
         "wait 25", "webcam status", f"framing {a.framing}", "hud 0"] + ([f"fps {a.fps_seconds} live"] if a.fps_seconds else []) + ["wait %d" % int(a.seconds + 40), "webcam status", "webcam off", "done"]
q = "keep=0&harness=1" + ("&mwhcam_trace=1" if a.live else f"&mwhcam_script={a.seed},{a.hold}") + a.query + "&mwhrun=" + quote(",".join(steps), safe="")
cam = ["--use-fake-device-for-media-stream", "--use-fake-ui-for-media-stream", f"--use-file-for-fake-video-capture={Path(a.video).resolve()}"]
with drive.Session(a.pub, out, query=q, viewport=a.viewport, tag="tongue", chrome_args=cam) as s:
    if not s.wait_marker(r"WEBCAM F " if a.live else r"WEBCAM SCRIPT", 900): print("no webcam frame"); sys.exit(1)
    s.sleep(12.0)   # (the framing again and the overlay hidden)
    size = s.page.evaluate(START, a.seconds)
    rec = s.page.evaluate("() => window.__rec")
    (out / "clip.webm").write_bytes(base64.b64decode(rec["b64"]))
    (out / "rec.json").write_text(json.dumps({"t0": rec["t0"], "t1": rec["t1"], "bytes": size, "preset": a.preset, "env": a.env, "seed": a.seed}), encoding="utf-8")
print("recorded", size)
