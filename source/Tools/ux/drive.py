"""Drives the web build with a real mouse and keyboard (Playwright), for the UX checks (Docs/UX_ROUND.md).

The engine's run_page.py has click and wheel steps but no button-down / move / button-up, so a handle drag or an orbit cannot be
sent through it. This module starts the same local server (serve.py), opens the page in Chrome the way run_page.py does (headed,
off-screen, muted, a profile of its own) and gives a test script the real input: move, down, up, drag along a path, wheel, keys,
console commands (the Development build's window.ueExec), screenshots, the game's own log lines (UE_RUN ...) and a screencast
based measure of the input-to-screen latency.

    from drive import Session
    with Session(stage, out, query="harness=1") as s:
        s.wait_marker(r"UE_RUN MWH_VIEW_READY", 300)
        s.click(1586, 74)
        s.drag([(960, 330), (900, 300)], steps=20)
        s.shot("after")

It also holds what the checks share: the page's screencast (Screencast, frame_grey; latency, step_response), a box's difference of two
screenshots (box_diff), a key chord, a typed spin box, the game's handles.
Paths come from Tools/mwh_path.py (Tools/local_paths.json or the environment): MWH_ENGINE, PROBE_CHROME, MWH_TMP.
"""
import os
import re
import shutil
import socket
import subprocess
import sys
import time
from pathlib import Path

from playwright.sync_api import sync_playwright

TOOLS = Path(__file__).resolve().parent.parent
sys.path.append(str(TOOLS))
from mwh_path import mwh_path  # noqa: E402


def free_port() -> int:
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


class Session:
    def __init__(self, stage, out, query="", viewport="1920x1080", net="", dpr=0.0, tag="ux", chrome_args=(), init_script="", real_window=False):
        # real_window: no emulated viewport; the browser's own window of that size (the screen's size and density cap it: on a 4K screen at 150 %
        # a window is 2560 x 1392 CSS pixels at devicePixelRatio 1.5), as a visitor's Chrome has it
        self.real_window = real_window
        self.stage = Path(stage).resolve()
        self.out = Path(out).resolve()
        self.out.mkdir(parents=True, exist_ok=True)
        self.query = query
        self.vw, self.vh = (int(v) for v in viewport.lower().split("x"))
        self.net = net
        self.dpr = dpr
        self.chrome_args = list(chrome_args)
        # (a script run in the page before its own: a probe that must see the page's first calls)
        self.init_script = init_script
        self.lines = []          # (seconds since the page started, type, text)
        self.t0 = time.monotonic()
        self.server = None
        self.pw = None
        self.ctx = None
        self.page = None
        self.cdp = None

    # ---- life ----
    def __enter__(self):
        engine = mwh_path("MWH_ENGINE")
        web = Path(engine) / "Engine" / "Platforms" / "Wasm" / "Build" / "Tools" / "web"
        py = Path(engine) / "Engine" / "Binaries" / "ThirdParty" / "Python3" / "Win64" / "python.exe"
        self.port = free_port()
        args = [str(py), "-I", str(web / "serve.py"), "--root", str(self.stage), "--port", str(self.port),
                "--log-json", str(self.out / "serve.jsonl")]
        if self.net:
            args += ["--net", self.net]
        self.server = subprocess.Popen(args, stdout=open(self.out / "serve.stdout.txt", "w"),
                                       stderr=open(self.out / "serve.stderr.txt", "w"),
                                       creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        for _ in range(100):
            try:
                socket.create_connection(("127.0.0.1", self.port), 0.3).close()
                break
            except OSError:
                time.sleep(0.3)
        tmp = mwh_path("MWH_TMP")
        Path(tmp).mkdir(parents=True, exist_ok=True)
        os.environ["TMP"] = tmp
        os.environ["TEMP"] = tmp
        profile = self.out / "profile"
        self.pw = sync_playwright().start()
        opts = {}
        if self.dpr:
            opts["device_scale_factor"] = self.dpr
        extra = list(self.chrome_args)
        if self.real_window:
            opts["no_viewport"] = True
            opts.pop("device_scale_factor", None)
            extra.append(f"--window-size={self.vw},{self.vh}")
        else:
            opts["viewport"] = {"width": self.vw, "height": self.vh}
        self.ctx = self.pw.chromium.launch_persistent_context(
            str(profile), executable_path=mwh_path("PROBE_CHROME"), headless=False,
            args=["--enable-unsafe-webgpu", "--disable-background-timer-throttling", "--disable-renderer-backgrounding",
                  "--disable-backgrounding-occluded-windows", "--autoplay-policy=no-user-gesture-required",
                  "--enable-features=SharedArrayBuffer", "--mute-audio", "--window-position=-32000,-32000", *extra],
            **opts)
        if self.init_script:
            self.ctx.add_init_script(script=self.init_script)
        self.page = self.ctx.pages[0] if self.ctx.pages else self.ctx.new_page()
        self.page.on("console", self._on_console)
        self.page.on("pageerror", lambda e: self.lines.append((self._t(), "pageerror", str(e)[:300])))
        self.t0 = time.monotonic()
        url = f"http://127.0.0.1:{self.port}/index.html" + (f"?{self.query}" if self.query else "")
        self.page.goto(url, wait_until="load", timeout=60000)
        return self

    def __exit__(self, *exc):
        try:
            (self.out / "console.log").write_text(
                "\n".join(f"[{t:9.3f}] {k}: {x}" for t, k, x in self.lines), encoding="utf-8")
        except Exception:
            pass
        try:
            if self.ctx:
                self.ctx.close()
        except Exception:
            pass
        try:
            if self.pw:
                self.pw.stop()
        except Exception:
            pass
        if self.server and self.server.poll() is None:
            self.server.kill()
        # the profile is this run's alone, and its service worker's cache holds the game's data (about 4 GB a run): never kept
        shutil.rmtree(self.out / "profile", ignore_errors=True)

    def _t(self):
        return time.monotonic() - self.t0

    def _on_console(self, message):
        text = message.text
        for line in text.splitlines() or [""]:
            self.lines.append((self._t(), message.type, line))

    # ---- waiting and reading ----
    def wait_marker(self, pattern, timeout=300.0, since=0):
        """Waits for a console line matching the regex (after line index `since`); returns (index, text), or None on timeout."""
        rx = re.compile(pattern)
        end = time.monotonic() + timeout
        seen = since
        while time.monotonic() < end:
            while seen < len(self.lines):
                if rx.search(self.lines[seen][2]):
                    return seen, self.lines[seen][2]
                seen += 1
            self.page.wait_for_timeout(100)
        return None

    def marker_count(self):
        return len(self.lines)

    def find(self, pattern, since=0):
        rx = re.compile(pattern)
        return [(t, x) for t, k, x in self.lines[since:] if rx.search(x)]

    def texts(self, since=0, pattern="UE_RUN MWH_"):
        """The console lines (from line index `since`) that hold `pattern`, plain text (not a regex)."""
        return [x for _, _, x in self.lines[since:] if pattern in x]

    def sleep(self, seconds):
        self.page.wait_for_timeout(int(seconds * 1000))

    # ---- input ----
    def move(self, x, y):
        self.page.mouse.move(x, y)

    def click(self, x, y, button="left"):
        self.page.mouse.click(x, y, button=button)

    def down(self, button="left"):
        self.page.mouse.down(button=button)

    def up(self, button="left"):
        self.page.mouse.up(button=button)

    def wheel(self, dy, x=None, y=None):
        if x is not None:
            self.page.mouse.move(x, y)
        self.page.mouse.wheel(0, dy)

    def key(self, name):
        self.page.keyboard.press(name)

    def hold_key(self, name):
        self.page.keyboard.down(name)

    def release_key(self, name):
        self.page.keyboard.up(name)

    def chord(self, modifiers, key):
        """A key with modifiers held across frames, as a hand does it (a press and its modifiers in one frame read as the plain key)."""
        for modifier in modifiers:
            self.hold_key(modifier)
        self.sleep(0.3)
        self.page.keyboard.down(key)
        self.sleep(0.12)
        self.page.keyboard.up(key)
        self.sleep(0.3)
        for modifier in reversed(modifiers):
            self.release_key(modifier)

    def chord_at_once(self, letter, shift=False, release=None):
        """Ctrl (and Shift) with a letter, pressed and released within one task of the page, so all of it is in one frame of the game. release: a drag's left button is let go
        at this place (x, y) right before it, in the same frame (call up() afterwards)."""
        self.page.evaluate("""([letter, shift, release]) => {
            const canvas = document.getElementById('canvas'), code = letter.toUpperCase().charCodeAt(0);
            canvas.focus();
            if (release) canvas.dispatchEvent(new MouseEvent('mouseup', { clientX: release[0], clientY: release[1], button: 0, bubbles: true, cancelable: true }));
            const send = (type, key, keyCode, held) => canvas.dispatchEvent(new KeyboardEvent(type, { key, keyCode, which: keyCode, bubbles: true, cancelable: true, ...held }));
            const ctrl = { ctrlKey: true }, both = { ctrlKey: true, shiftKey: shift };
            send('keydown', 'Control', 17, ctrl);
            if (shift) send('keydown', 'Shift', 16, both);
            send('keydown', letter, code, both);
            send('keyup', letter, code, both);
            if (shift) send('keyup', 'Shift', 16, ctrl);
            send('keyup', 'Control', 17, {});
        }""", [letter, shift, release and list(release)])

    def type_into(self, x, y, text):
        """A spin box: a click without a drag opens its text, the value typed, Enter."""
        self.click(x, y)
        self.sleep(0.4)
        self.page.keyboard.press("Control+A")
        self.page.keyboard.type(text)
        self.page.keyboard.press("Enter")
        self.sleep(1.5)

    def drag(self, path, steps=24, button="left", hold=0.0, pause=0.016, shots=None):
        """Presses at path[0], moves through the points (`steps` moves per segment, `pause` s apart) and releases at the end
        (after `hold` s). shots: {fraction: name} takes a screenshot at that fraction of the whole motion."""
        x0, y0 = path[0]
        self.page.mouse.move(x0, y0)
        self.page.mouse.down(button=button)
        total = steps * (len(path) - 1)
        done = 0
        pending = sorted((shots or {}).items())
        for (xa, ya), (xb, yb) in zip(path, path[1:]):
            for i in range(1, steps + 1):
                f = i / steps
                self.page.mouse.move(xa + (xb - xa) * f, ya + (yb - ya) * f)
                done += 1
                self.page.wait_for_timeout(int(pause * 1000))
                while pending and done / total >= pending[0][0]:
                    self.shot(pending.pop(0)[1])
        if hold:
            self.sleep(hold)
        self.page.mouse.up(button=button)

    def exec(self, command):
        """A console command through the Development build's window.ueExec (not in Shipping)."""
        return self.page.evaluate("c => typeof window.ueExec === 'function' ? (window.ueExec(c), true) : false", command)

    # ---- pictures ----
    def shot(self, name):
        path = self.out / f"{re.sub(r'[^A-Za-z0-9_.-]', '_', name)}.png"
        self.page.screenshot(path=str(path), timeout=60000)
        return path

    # ---- latency ----
    def latency(self, region, move_from, move_to, runs=20, settle=0.35):
        """Input-to-screen latency: a mouse move is sent, and the time until the compositor shows a frame that differs from the
        one before is taken from the page's screencast (Chrome's frame timestamps) against the send time (both the same clock,
        this machine's). region = (x, y, w, h) of the area that changes. Returns the list of latencies in milliseconds.
        Needs Pillow and numpy in the running Python (the look venv)."""
        import numpy as np
        out = []
        pos = [move_from, move_to]
        with Screencast(self, quality=60) as cast:
            frames = cast.frames
            for run in range(runs):
                a = pos[run % 2]
                b = pos[(run + 1) % 2]
                self.page.mouse.move(*a)
                self.page.wait_for_timeout(int(settle * 1000))
                frames.clear()
                self.page.wait_for_timeout(120)
                if not frames:
                    continue
                base = frame_grey(frames[-1][1], region)
                frames.clear()
                t_send = time.time()
                self.page.mouse.move(*b)
                end = time.time() + 1.0
                hit = None
                scanned = 0
                while time.time() < end and hit is None:
                    self.page.wait_for_timeout(4)
                    while scanned < len(frames):
                        ts, data = frames[scanned]
                        scanned += 1
                        if np.abs(frame_grey(data, region) - base).mean() > 0.35:
                            hit = ts
                            break
                if hit is not None:
                    out.append((hit - t_send) * 1000.0)
        return out


class Screencast:
    """The page's own frames as Chrome's compositor shows them (DevTools' screencast), for a measure on the screen itself. While it runs,
    `frames` fills with (Chrome's timestamp, in seconds since the epoch on this machine's clock as time.time() gives it; the picture, base64),
    each frame acknowledged so the next one comes. start() and stop(), or a with block; stop() never raises (a page that is gone has stopped)."""

    def __init__(self, session, fmt="jpeg", quality=80):
        self.cdp = session.ctx.new_cdp_session(session.page)
        self.frames = []
        self.params = {"format": fmt, "everyNthFrame": 1}
        if fmt == "jpeg":
            self.params["quality"] = quality
        self.cdp.on("Page.screencastFrame", self._on_frame)

    def _on_frame(self, params):
        self.frames.append((params["metadata"]["timestamp"], params["data"]))
        try:
            self.cdp.send("Page.screencastFrameAck", {"sessionId": params["sessionId"]})
        except Exception:
            pass

    def start(self):
        self.cdp.send("Page.startScreencast", self.params)
        return self

    def stop(self):
        try:
            self.cdp.send("Page.stopScreencast")
        except Exception:
            pass

    def __enter__(self):
        return self.start()

    def __exit__(self, *exc):
        self.stop()


def frame_image(data):
    """A screencast frame (base64) as a Pillow image."""
    import base64
    import io
    from PIL import Image
    return Image.open(io.BytesIO(base64.b64decode(data)))


def frame_grey(data, region=None, dtype="int16"):
    """A screencast frame (base64) as a luma array (numpy), cut to region = (x, y, w, h) when given."""
    import numpy as np
    grey = np.asarray(frame_image(data).convert("L"), dtype=dtype)
    if region:
        x, y, w, h = region
        grey = grey[y:y + h, x:x + w]
    return grey


def step_response(session, action, region, seconds=1.2, threshold=0.35):
    """How a move settles on screen: the page's screencast while action() runs, the time from the action to the first frame that differs
    from the last frame before it (the response), and to the last frame that still differs from the final one (when the move has settled).
    region = (x, y, w, h). Returns {"first_change_ms", "settled_ms", "frames_after", "trace": [(ms, mean abs difference to the final
    frame)]}; the times are None when nothing changed."""
    import numpy as np
    with Screencast(session, quality=70) as cast:
        session.sleep(0.5)
        t0 = time.time()
        action()
        session.sleep(seconds)
    imgs = [(t, frame_grey(d, region, np.float32)) for t, d in cast.frames]
    before = [im for t, im in imgs if t < t0]
    after = [(t, im) for t, im in imgs if t >= t0]
    result = {"first_change_ms": None, "settled_ms": None, "frames_after": len(after), "trace": []}
    if not before or not after:
        return result
    base, last = before[-1], after[-1][1]
    for t, im in after:
        if result["first_change_ms"] is None and np.abs(im - base).mean() > threshold:
            result["first_change_ms"] = round((t - t0) * 1000)
        if np.abs(im - last).mean() > threshold:
            result["settled_ms"] = round((t - t0) * 1000)
    result["trace"] = [(round((t - t0) * 1000), round(float(np.abs(im - last).mean()), 2)) for t, im in after][:40]
    return result


def box_diff(path_a, path_b, box):
    """The mean absolute difference per pixel of a box (x0, y0, x1, y1) of two screenshots, 0..255 (numpy, Pillow)."""
    import numpy as np
    from PIL import Image
    a = np.asarray(Image.open(path_a).convert("RGB"), dtype=np.int16)[box[1]:box[3], box[0]:box[2]]
    b = np.asarray(Image.open(path_b).convert("RGB"), dtype=np.int16)[box[1]:box[3], box[0]:box[2]]
    return round(float(np.abs(a - b).mean()), 3)


def stats(values):
    if not values:
        return {"n": 0}
    v = sorted(values)
    pick = lambda q: v[min(len(v) - 1, int(q * len(v)))]
    return {"n": len(v), "min": round(v[0], 1), "p50": round(pick(0.5), 1), "p90": round(pick(0.9), 1), "max": round(v[-1], 1)}


def parse_handles(lines):
    """The handles a mwh.handles step logged (one 'MWH handle <i> world=.. screen=x,y visible=v [radius=r kind=face|body own=j]
    region=<name> label=<text>' line each; the Blend panel lists the face's handles, then the body's)."""
    out = []
    rx = re.compile(r"MWH handle (\d+) world=\S+ screen=(-?[\d.]+),(-?[\d.]+) visible=(\d)(?: radius=([\d.]+) kind=(\w+) own=(-?\d+))?"
                    r"(?: region=(\S*))?(?: label=(.*))?$")
    for _, _, text in lines:
        m = rx.search(text)
        if m:
            out.append({"i": int(m.group(1)), "x": float(m.group(2)), "y": float(m.group(3)), "visible": m.group(4) == "1",
                        "radius": float(m.group(5) or 0), "kind": m.group(6) or "face", "own": int(m.group(7) or m.group(1)),
                        "region": m.group(8) or "", "label": (m.group(9) or "").strip()})
    return out


def read_handles(session, wait=6.0):
    """Asks the game to log its handles and returns them (Development build)."""
    mark = session.marker_count()
    session.exec("mwh.handles")
    got = session.wait_marker(r"MWH handles n=\d+", wait, since=mark)
    if not got:
        return []
    session.sleep(0.4)
    return parse_handles(session.lines[got[0]:])
