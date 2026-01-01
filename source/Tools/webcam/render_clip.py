"""Records the game playing a body clip as a video (Docs/MOCAP_ROUND.md): the ground truth for Full body's accuracy. A preset plays a clip of
the library framed whole (mwh.framing body); the page's canvas is recorded by the browser (canvas.captureStream + MediaRecorder, VP9) while
the game logs the limbs' directions each frame (mwh.Trace.Bones: UE_RUN MWH_BONES). The video then plays as Chrome's fake camera into the
same build's Full body (Tools/webcam/run_mocap.ps1), whose MWH_BONES lines are compared with these (Tools/webcam/mocap_accuracy.py).
Muted, off-screen Chrome (Tools/ux/drive.py), its own profile, deleted afterwards. Heavy: one at a time (Tools/heavy_lock.ps1).

Usage: python -I Tools/webcam/render_clip.py <publish folder> <out folder> --clip BodyROM --seconds 40 [--preset Kelvin] [--viewport 1280x720]
Writes <out>/clip.webm, <out>/console.log, <out>/bones.txt (the MWH_BONES lines while recording) and <out>/rec.json (its start and end in the
page's clock); convert with ffmpeg to a .y4m for the fake camera.
"""
import argparse
import base64
import json
import sys
import time
from pathlib import Path
from urllib.parse import quote

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "ux"))
from drive import Session  # noqa: E402

START = """(seconds) => new Promise((resolve, reject) => {
  const c = document.querySelector('canvas');
  if (!c) return reject('no canvas');
  const stream = c.captureStream(30);
  const rec = new MediaRecorder(stream, { mimeType: 'video/webm;codecs=vp9', videoBitsPerSecond: 12e6 });
  const parts = [];
  rec.ondataavailable = (e) => { if (e.data.size) parts.push(e.data); };
  const t0 = performance.now();
  console.log('UE_RUN MWH_REC_START ' + t0.toFixed(1));
  rec.onstop = async () => {
    const t1 = performance.now();
    console.log('UE_RUN MWH_REC_END ' + t1.toFixed(1));
    const buf = new Uint8Array(await new Blob(parts, { type: 'video/webm' }).arrayBuffer());
    let s = '';
    for (let i = 0; i < buf.length; i += 0x8000) s += String.fromCharCode.apply(null, buf.subarray(i, i + 0x8000));
    window.__rec = { b64: btoa(s), t0, t1 };
    resolve(buf.length);
  };
  rec.start(1000);
  setTimeout(() => rec.stop(), seconds * 1000);
})"""


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("pub")
    ap.add_argument("out")
    ap.add_argument("--clip", default="BodyROM")
    ap.add_argument("--seconds", type=float, default=40)
    ap.add_argument("--preset", default="Kelvin")
    ap.add_argument("--viewport", default="1280x720")
    ap.add_argument("--framing", default="far")
    ap.add_argument("--steps", default="", help="extra script steps while it records, ',' between them (e.g. a reach: 'wait 10,reach r belly')")
    args = ap.parse_args()
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    steps = [f"preset {args.preset}", "wait 3", "body", "preview", "wait 30", "framing " + args.framing, "exec mwh.Trace.Bones 1",
             f"clip {args.clip}", "wait 2", "framing " + args.framing, "hud 0"] + [x.strip() for x in args.steps.split(",") if x.strip()] + ["wait %d" % int(args.seconds + 30), "done"]
    q = "keep=0&harness=1&mwhrun=" + quote(",".join(steps), safe="")
    with Session(args.pub, out, query=q, viewport=args.viewport, tag="render") as s:
        # (the bones' trace starts just before the clip: a Shipping build logs no clip line; the clip, its framing and the hidden overlay follow within seconds)
        got = s.wait_marker(r"UE_RUN MWH_BONES", 600)
        if not got:
            print("the clip never started")
            sys.exit(1)
        s.sleep(8.0)
        size = s.page.evaluate(START, args.seconds)
        rec = s.page.evaluate("() => window.__rec")
        (out / "clip.webm").write_bytes(base64.b64decode(rec["b64"]))
        (out / "rec.json").write_text(json.dumps({"t0": rec["t0"], "t1": rec["t1"], "bytes": size}), encoding="utf-8")
        lines = [x for _, _, x in s.lines]
        (out / "console.log").write_text("\n".join(lines), encoding="utf-8")
        (out / "bones.txt").write_text("\n".join(x for x in lines if "MWH_BONES" in x or "MWH_REC_" in x), encoding="utf-8")
    print(f"recorded {size} bytes, {len([x for x in lines if 'MWH_BONES' in x])} bone lines")


if __name__ == "__main__":
    main()
