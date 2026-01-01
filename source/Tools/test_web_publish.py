"""A build of web_publish.py that fails leaves the page published before as it was, and the next one goes through.

  python Tools/test_web_publish.py        (a tiny stage in a temporary folder beside --work, default: this script's folder's parent; no node needed)
"""
import argparse
import contextlib
import hashlib
import io
import json
import shutil
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import web_publish  # noqa: E402

fails = passes = 0


def check(ok, what):
    global fails, passes
    if ok:
        passes += 1
    else:
        fails += 1
        print("FAIL " + what)


def make_stage(root: Path, seed: bytes) -> dict:
    """A stage of three game files whose bytes follow seed; returns {url: sha1}"""
    if root.exists():
        shutil.rmtree(root)
    files = {"Game/Content/Paks/a.ucas": seed * 5000, "Game/Content/Paks/b.ucas": b"b" * 9000, "Engine/c.bin": seed * 40}
    listing = []
    for url, data in files.items():
        p = root / url
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(data)
        listing.append({"url": url, "size": len(data), "sha1": hashlib.sha1(data).hexdigest()})
    (root / "wasm-cache.json").write_text(json.dumps(listing), encoding="utf-8")
    (root / "wasm-manifest.json").write_text("{}", encoding="utf-8")
    (root / "index.html").write_text("<html></html>", encoding="utf-8")
    (root / "sw.js").write_text("stock", encoding="utf-8")
    return {e["url"]: e["sha1"] for e in listing}


def record(path: Path, sha1s: dict) -> str:
    """A console log with the start-up record of a build with these files"""
    out = {"__order": [["Game/Content/Paks/a.ucas", 0, 1], ["Game/Content/Paks/b.ucas", 0, 0]]}
    out.update({u: {"sha1": s, "blocks": [[0, 1]]} for u, s in sha1s.items()})
    path.write_text("x\nSW OD STARTUP " + json.dumps(out) + "\n", encoding="utf-8")
    return str(path)


def run(*args) -> tuple[int, str]:
    text = io.StringIO()
    code = 0
    with contextlib.redirect_stdout(text), contextlib.redirect_stderr(text):
        try:
            web_publish.main([str(a) for a in args])
        except SystemExit as e:
            code = int(e.code or 0)
    return code, text.getvalue()


def snapshot(folder: Path) -> dict:
    return {p.relative_to(folder).as_posix(): hashlib.sha1(p.read_bytes()).hexdigest() for p in sorted(folder.rglob("*")) if p.is_file()}


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--work", default=str(Path(__file__).resolve().parent.parent))
    work = Path(tempfile.mkdtemp(prefix="test_web_publish_", dir=parser.parse_args().work))
    try:
        stage, out = work / "stage", work / "pub"
        build = ["build", "--stage", stage, "--out", out, "--compress", "none", "--block-size", "4KiB", "--jobs", "1", "--force"]
        first = make_stage(stage, b"one")
        log1 = record(work / "one.log", first)
        code, text = run(*build, "--startup", log1)
        check(code == 0 and (out / "ondemand.json").is_file() and (out / "sw.js").read_text(encoding="utf-8") != "stock", f"a first build ({code}: {text[-300:]})")
        check(sorted(p.name for p in work.iterdir()) == ["one.log", "pub", "stage"] and not (out / web_publish.BUILDING_MARK).exists(), "a first build leaves nothing beside itself")
        before = snapshot(out)

        # the content changes, the record is the old build's: refused at once, the page stays
        second = make_stage(stage, b"two")
        code, text = run(*build, "--startup", log1)
        check(code == 2 and "record is from another build" in text and snapshot(out) == before, f"an old start-up record: refused, the page untouched ({code}: {text[-300:]})")
        check(not (work / "pub.new").exists(), "an old start-up record: refused before anything is written")

        # a failure at the end of the build (its groups cannot be read): the page stays too
        bad = work / "groups.json"
        bad.write_text("{not json", encoding="utf-8")
        try:
            code, text = run(*build, "--groups", bad)
        except Exception as e:  # (a traceback in the tool: a failure like any other)
            code, text = 1, repr(e)
        check(code != 0 and snapshot(out) == before and (work / "pub.new").exists(), f"a build that fails late: the page untouched ({code})")

        # the retry goes through and replaces it
        code, text = run(*build, "--startup", record(work / "two.log", second))
        manifest = json.loads((out / "ondemand.json").read_text(encoding="utf-8"))
        check(code == 0 and manifest["files"]["Game/Content/Paks/a.ucas"]["sha1"] == second["Game/Content/Paks/a.ucas"] and manifest["startup"], f"the retry replaces the page ({code}: {text[-300:]})")
        check(not (work / "pub.new").exists() and not (work / "pub.old").exists(), "the retry leaves nothing beside it")

        # a folder of somebody else's in the way is not deleted
        other = work / "pub.new"
        other.mkdir()
        (other / "mine.txt").write_text("mine", encoding="utf-8")
        code, text = run(*build)
        check(code == 2 and (other / "mine.txt").is_file(), f"a folder in the way is not deleted ({code})")
    finally:
        shutil.rmtree(work, ignore_errors=True)
    print(f"{'FAILED' if fails else 'OK'}: {passes} checks passed, {fails} failed")
    return 1 if fails else 0


if __name__ == "__main__":
    raise SystemExit(main())
