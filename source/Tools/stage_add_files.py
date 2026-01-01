"""Adds loose content files to an existing staged web build, without a restage.

A build stages some of the project's content as loose files (RuntimeDependencies ... NonUFS in the module's Build.cs: here Content/MwhRig/*, the
rig model and the presets' rig packs). The page finds them in the stage's two lists: wasm-manifest.json (path, url, size, sha1: what the game's
file system reads by range) and wasm-cache.json (url, size, sha1, br: what the page's worker and the publish tools verify). A file of that kind
made after the stage (a rig pack baked later: Docs/RIG_ROUND.md) only needs to be copied in and listed: this copies each file to the same path
under the stage's project folder and writes or renews its entry in both lists (kept sorted, as staging writes them; no .br copy is made, so
"br" is 0, as for the packs the stage already has), and drops the lists' stale .br copies. Containers are not touched: a publish of the stage
can reuse its container listings (Tools/publish_web.ps1 -ReuseListings).
The stage's lock (the engine's stage_lock.py) is held while it works when --engine is given.

  python -I Tools/stage_add_files.py --project <Project.uproject> --stage <staged Wasm folder> [--engine <engine root>] <file under the project's Content folder> ...
"""
import argparse
import hashlib
import json
import os
import shutil
import sys


def sha1_of(path):
    digest = hashlib.sha1()
    with open(path, "rb") as handle:
        for block in iter(lambda: handle.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()


def write_list(path, entries):
    """the layout staging writes: one entry per line inside a JSON array"""
    temp = path + ".tmp"
    with open(temp, "w", encoding="utf-8", newline="\n") as handle:
        handle.write("[\n" + ",\n".join("  " + json.dumps(e) for e in entries) + "\n]\n")
    os.replace(temp, path)
    if os.path.exists(path + ".br"):
        os.remove(path + ".br")


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--project", required=True)
    ap.add_argument("--stage", required=True)
    ap.add_argument("--engine", default=os.environ.get("MWH_ENGINE", ""), help="the engine's root (for its stage lock); without it the lock is not taken")
    ap.add_argument("files", nargs="+")
    a = ap.parse_args()
    project_dir = os.path.dirname(os.path.abspath(a.project))
    project = os.path.splitext(os.path.basename(a.project))[0]
    stage = os.path.abspath(a.stage)
    manifest_path, cache_path = os.path.join(stage, "wasm-manifest.json"), os.path.join(stage, "wasm-cache.json")
    if not os.path.isfile(manifest_path) or not os.path.isfile(cache_path):
        sys.exit(f"no wasm-manifest.json and wasm-cache.json in {stage}: stage and package the build first")
    lock = None
    if a.engine:
        sys.path.insert(0, os.path.join(a.engine, "Engine", "Platforms", "Wasm", "Build", "Tools", "web"))
        import stage_lock  # noqa: E402
        lock = stage_lock.hold(stage_lock.stage_path(stage))
        lock.__enter__()
    try:
        manifest = {e["path"]: e for e in json.load(open(manifest_path, encoding="utf-8"))}
        cache = {e["url"]: e for e in json.load(open(cache_path, encoding="utf-8"))}
        for source in a.files:
            source = os.path.abspath(source)
            relative = os.path.relpath(source, project_dir).replace("\\", "/")
            if relative.startswith("..") or not relative.startswith("Content/"):
                sys.exit(f"{source} is not under {project_dir}\\Content")
            url = f"{project}/{relative}"
            target = os.path.join(stage, *url.split("/"))
            os.makedirs(os.path.dirname(target), exist_ok=True)
            shutil.copyfile(source, target)
            if os.path.exists(target + ".br"):
                os.remove(target + ".br")
            size, sha1 = os.path.getsize(target), sha1_of(target)
            print(("renewed " if url in cache else "added   ") + url, size, "bytes", flush=True)
            # (a renewed entry keeps the tags staging gave it; a new one is a plain loose file, as its neighbours are)
            manifest["/" + url] = dict(manifest.get("/" + url, {}), path="/" + url, url=url, size=size, sha1=sha1)
            cache[url] = dict(cache.get(url, {}), url=url, size=size, sha1=sha1, br=0)
        write_list(manifest_path, [manifest[k] for k in sorted(manifest)])
        write_list(cache_path, [cache[k] for k in sorted(cache)])
        print(len(manifest), "entries in wasm-manifest.json,", len(cache), "in wasm-cache.json", flush=True)
    finally:
        if lock:
            lock.__exit__(None, None, None)


if __name__ == "__main__":
    main()
