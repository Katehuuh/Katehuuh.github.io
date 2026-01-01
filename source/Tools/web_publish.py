#!/usr/bin/env python3
"""web_publish.py: make a staged UE 5.9 Wasm build load on demand from a static host with a per-file size limit.

A stage's stock service worker (sw.js) downloads every game file whole. This tool copies a staged folder into a publishable
folder where the page's worker is Web/sw_ondemand.js instead: it reads each file as blocks when the engine or the page asks for
them, from data files of at most --part-size bytes (big files split into parts, small ones optionally packed together, blocks
optionally stored compressed: zstd frames (Tools/zstd_blocks.mjs, node 22.15 or later; the default where node has it) or raw
deflate). The layout goes into ondemand.json beside the page; the worker reads it at every page load.

Commands (Python 3.10+, standard library only, plus node for zstd; safe to run with python -I):
  build  --stage <staged Wasm folder> --out <folder> [--part-size 95MiB] [--block-size 1MiB] [--compress auto|none]
         [--codec auto|zstd|deflate] [--zstd-level 19] [--zstd-shuffle 4] [--store-raw REGEX]
         [--pack-below 0] [--readahead 16MiB] [--startup <console.log>] [--data-base-url URL] [--inject-isolation]
         [--jobs N] [--sw <worker.js>] [--no-tag-late] [--no-verify] [--force]
      Writes one folder that a host (or Build/Tools/web/serve.py) serves as it is: the page, the manifests, the worker as sw.js,
      ondemand.json, and the data files at their own relative paths.
  split  --from <build folder> --page <folder> --data <folder> [--data-base-url URL]
      Separates a build into the page (index.html, scripts, manifests, sw.js, ondemand.json) and the data files, for a page
      host and a data host (for example a git branch read through raw URLs pinned to a commit sha).
  pin    --page <folder> --data-base-url URL
      Points a page at its data host (rewrites "base" in ondemand.json; the blocks and their cache keys stay the same).
  swap-code --page <published page folder> [--binaries <project>/Binaries/Wasm] [--web <project>/Web] --out-page <folder> --out-data <folder>
      A change of the code alone: the game's module and script (and the page's own scripts) take the place of the published ones. Needs the
      page folder only, none of the data; --out-data gets the one or two data files to upload over the old ones.
  report --log <serve.py --log-json file> --root <served folder> [--console <run_page console.log>] [--until "<console text>"] [--json out.json]
      Sums a served run: bytes and requests per file, whole-file GETs vs ranges, and (with ondemand.json) bytes per game file,
      the requests that crossed from one part to the next, and the worker's own read/fetch counts from the console.
  startup --published <build folder> --console <run_page console.log> [...] | --clear
      (Re)writes a build's start-up set (the blocks a recorded start read, in its order: Web/DELIVERY.md 3) in place.
  build also takes --page-meta NAME=VALUE (a page setting packaging has no key for) and --tier-feature TIER=FEATURE (a WebGPU
  feature the page requires before it picks that renderer tier).

Nothing here edits the stage: build reads it and writes --out. The stage's .br siblings are left out (the worker reads ranges;
a stale sw.js.br beside a new sw.js would even bring the stock worker back on a host that serves .br).
"""

from __future__ import annotations

import argparse
import contextlib
import hashlib
import html
import io
import json
import os
import posixpath
import re
import shutil
import sys
import tempfile
import time
import zlib
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

FORMAT = "ue-ondemand/1"
TOOL = "web_publish.py/1"
KIB, MIB, GIB = 1 << 10, 1 << 20, 1 << 30
GITHUB_HARD_LIMIT = 100 * 1000 * 1000   # GitHub refuses a pushed file over 100 MB (its own number; 95 MiB stays under it)
CODE_RE = re.compile(r"/Binaries/Wasm/[^/]+\.(?:js|wasm)$")
CONTAINER_SUFFIXES = (".ucas", ".utoc", ".pak")
STALE_SUFFIXES = (".ucas", ".utoc", ".pak", ".ushaderbytecode", ".bin", ".upipelinecache", ".onnx", ".q8", ".task")   # data a stage can keep from an earlier build
PACK_DIR = "ondemand-packs"


def die(message: str) -> None:
    print(f"web_publish: error: {message}", file=sys.stderr)
    raise SystemExit(2)


def parse_size(text: str) -> int:
    m = re.fullmatch(r"\s*(\d+(?:\.\d+)?)\s*([KMG]i?B?|B)?\s*", text, re.IGNORECASE)
    if not m:
        raise argparse.ArgumentTypeError(f"not a size: {text!r} (bytes, or a number with KiB, MiB or GiB)")
    unit = (m.group(2) or "B").upper().rstrip("B").rstrip("I")
    return int(float(m.group(1)) * {"": 1, "K": KIB, "M": MIB, "G": GIB}[unit])


def mib(n: int) -> str:
    return f"{n / MIB:.1f} MiB"


def rel_posix(path: Path, root: Path) -> str:
    return path.relative_to(root).as_posix()


def safe_rel(url: str) -> str:
    """A listed url as a relative path inside the folder: no scheme, no absolute path, no dot segments"""
    clean = posixpath.normpath(url.split("?", 1)[0].split("#", 1)[0])
    if re.match(r"^[a-z][a-z0-9+.-]*:", url, re.IGNORECASE) or clean.startswith(("/", "../")) or clean in (".", "..") \
            or any(part in ("", ".", "..") for part in clean.split("/")):
        die(f"a listed url is not a relative path inside the stage: {url!r}")
    return clean


# ------------------------------------------------------------------------------------------------------------------------------
# build

def compress_block(data: bytes, level: int) -> bytes:
    c = zlib.compressobj(level, zlib.DEFLATED, -15, 9)
    out = c.compress(data) + c.flush()
    return out if len(out) < len(data) else data   # a block that does not shrink is stored raw


# zstd, which Python 3.10-3.13 has no module for: Tools/zstd_blocks.mjs does it (node 22.15 or later, node:zlib; no packages).
# Compression: one run per file and candidate byte-plane count (the file's blocks as independent frames on node's thread pool);
# decoding (only for the read-back check of verify): one node process that answers a block at a time over a pipe.
ZSTD_TOOL = Path(__file__).resolve().parent / "zstd_blocks.mjs"


def find_node() -> str | None:
    """A node that has zstd in node:zlib (22.15 or later), or None"""
    import subprocess
    candidates = [os.environ.get("NODE", ""), shutil.which("node") or ""]
    for c in candidates:
        if not c:
            continue
        try:
            r = subprocess.run([c, "-e", "process.exit(typeof require('zlib').zstdCompress==='function'?0:1)"], capture_output=True, timeout=30)
        except (OSError, subprocess.SubprocessError):
            continue
        if r.returncode == 0:
            return c
    return None


def zstd_compress_file(node: str, src: Path, dest: Path, bs: int, level: int, shuffle: int, threads: int) -> list[int]:
    """The stored size of every block of src (zstd frames written to dest, a block that does not shrink as it is)"""
    import subprocess
    r = subprocess.run([node, str(ZSTD_TOOL), "--src", str(src), "--bs", str(bs), "--level", str(level), "--shuffle", str(shuffle),
                        "--out", str(dest), "--threads", str(threads)], capture_output=True, text=True)
    if r.returncode != 0:
        die(f"{src}: zstd_blocks.mjs failed ({r.returncode}): {r.stderr.strip()[:400]}")
    return json.loads(r.stdout.strip().splitlines()[-1])["sizes"]


class ZstdDecoder:
    """node zstd_blocks.mjs --decode-stdio: decode(stored, own, shuffle) -> the block's own bytes"""

    def __init__(self, node: str):
        import subprocess
        self.p = subprocess.Popen([node, str(ZSTD_TOOL), "--decode-stdio", "1"], stdin=subprocess.PIPE, stdout=subprocess.PIPE)

    def decode(self, stored: bytes, own: int, shuffle: int) -> bytes:
        import struct
        self.p.stdin.write(struct.pack("<III", len(stored), own, shuffle) + stored)
        self.p.stdin.flush()
        head = self.p.stdout.read(4)
        n = struct.unpack("<I", head)[0] if len(head) == 4 else 0xFFFFFFFF
        if n == 0xFFFFFFFF:
            raise ValueError("a zstd block did not decode")
        return self.p.stdout.read(n)

    def close(self) -> None:
        self.p.stdin.close()
        self.p.wait(timeout=30)


class Encoded:
    """One game file as blocks: its CRCs, its stored block sizes and where its stored bytes are (the stage file itself when
    stored raw, else a temporary file of the compressed blocks)"""

    def __init__(self, url: str, size: int, sha1: str, bs: int):
        self.url, self.size, self.sha1, self.bs = url, size, sha1, bs
        self.crcs: list[int] = []
        self.stored_sizes: list[int] = []   # per block
        self.z = ""                          # "" (stored as it is), "deflate-raw" or "zstd"
        self.sh = 0                          # the byte planes of a zstd file's blocks (0: none)
        self.source: Path | None = None      # the stored bytes
        self.temp = False
        self.segs: list[list[int]] = []      # [data index, offset, length]

    @property
    def stored(self) -> int:
        return sum(self.stored_sizes)


def encode(url: str, entry: dict, src: Path, bs: int, compress: str, min_saving: float, level: int,
           pool: ThreadPoolExecutor, tmpdir: Path, zstd: dict | None = None, store_raw: re.Pattern | None = None) -> Encoded:
    """zstd: {node, level, min_saving, shuffles, threads} to store the file's blocks as zstd frames, the byte planes (of shuffles)
    that make the smallest; without it raw deflate as before. A file that store_raw matches is stored as it is without a trial."""
    size = src.stat().st_size
    if size != entry.get("size"):
        die(f"{url}: {size} bytes on disk, wasm-cache.json lists {entry.get('size')} (a stage changed after packaging?)")
    e = Encoded(url, size, str(entry.get("sha1", "")).lower(), bs)
    if store_raw is not None and store_raw.search(url):
        compress = "none"
    h = hashlib.sha1()
    temp = None
    comp_total = 0
    batch = 64
    with open(src, "rb") as f:
        if compress != "none" and not zstd:
            fd, name = tempfile.mkstemp(dir=tmpdir, suffix=".odz")
            temp = (Path(name), os.fdopen(fd, "wb"))
        while True:
            blocks = [f.read(bs) for _ in range(batch)]
            blocks = [b for b in blocks if b]
            if not blocks:
                break
            for b in blocks:
                h.update(b)
                e.crcs.append(zlib.crc32(b) & 0xFFFFFFFF)
            if temp:
                for b, c in zip(blocks, pool.map(lambda x: compress_block(x, level), blocks)):
                    temp[1].write(c)
                    e.stored_sizes.append(len(c))
                    comp_total += len(c)
            else:
                e.stored_sizes.extend(len(b) for b in blocks)
    if e.sha1 and h.hexdigest() != e.sha1:
        die(f"{url}: sha1 {h.hexdigest()} on disk, wasm-cache.json lists {e.sha1}")
    e.sha1 = h.hexdigest()
    if temp:
        temp[1].close()
        if size and comp_total <= size * (1 - min_saving):
            e.z, e.source, e.temp = "deflate-raw", temp[0], True
        else:
            temp[0].unlink()
    elif zstd and compress != "none" and size:
        best = None   # (stored total, shuffle, sizes, file)
        for sh in zstd["shuffles"]:
            fd, name = tempfile.mkstemp(dir=tmpdir, suffix=".odz")
            os.close(fd)
            sizes = zstd_compress_file(zstd["node"], src, Path(name), bs, zstd["level"], sh, zstd["threads"])
            if best is None or sum(sizes) < best[0]:
                if best is not None:
                    best[3].unlink()
                best = (sum(sizes), sh, sizes, Path(name))
            else:
                Path(name).unlink()
        if best[0] <= size * (1 - zstd["min_saving"]):
            e.z, e.sh, e.stored_sizes, e.source, e.temp = "zstd", best[1], best[2], best[3], True
        else:
            best[3].unlink()
    if not e.z:
        e.stored_sizes = [min(bs, size - i * bs) for i in range(len(e.crcs))]
        e.source = src
    return e


class DataWriter:
    """The data files: each written once, with its sha1"""

    def __init__(self, out: Path):
        self.out = out
        self.files: list[dict] = []

    def add(self, url: str, write) -> int:
        dest = self.out / url
        dest.parent.mkdir(parents=True, exist_ok=True)
        h = hashlib.sha1()
        with open(dest, "wb") as f:
            write(f, h)
        self.files.append({"url": url, "size": dest.stat().st_size, "sha1": h.hexdigest()})
        return len(self.files) - 1


def copy_span(src: Path, offset: int, length: int, f, h) -> None:
    with open(src, "rb") as s:
        s.seek(offset)
        left = length
        while left:
            chunk = s.read(min(8 * MIB, left))
            if not chunk:
                die(f"{src}: short read")
            f.write(chunk)
            h.update(chunk)
            left -= len(chunk)


# A build is written beside the folder it is for (<out>.new, with this mark in it while it is not whole) and takes its place at the end, so a
# build that fails, whatever for, leaves the published page as it was and nothing a retry would stumble over
BUILDING_MARK = ".web_publish-building"


def start_staging(final: Path, needed: int) -> Path:
    """The empty folder a build for final is written into. On a disk without room for the old page and the new one (needed bytes at most),
    the old page goes first, as the build could not be made otherwise"""
    staging = final.with_name(final.name + ".new")
    if staging.exists() and any(staging.iterdir()):
        if not (staging / BUILDING_MARK).is_file():
            die(f"{staging} is in the way: a build is written there first (this tool did not leave it: move it or delete it)")
        shutil.rmtree(staging)
    staging.mkdir(parents=True, exist_ok=True)
    (staging / BUILDING_MARK).write_text("a build of web_publish.py that did not end\n", encoding="utf-8")
    if final.exists() and any(final.iterdir()) and shutil.disk_usage(staging).free < needed:
        print(f"web_publish: warning: no room for a second build ({mib(needed)}): the earlier one in {final} is deleted first")
        shutil.rmtree(final)
    return staging


def finish_staging(staging: Path, final: Path) -> None:
    """The whole build in staging becomes final"""
    (staging / BUILDING_MARK).unlink()
    old = None
    if final.exists():
        if any(final.iterdir()):
            old = final.with_name(final.name + ".old")
            if old.exists():
                shutil.rmtree(old)
            rename_folder(final, old, f"the new build is whole, in {staging}; the old one is still in {final}")
        else:
            final.rmdir()
    rename_folder(staging, final, f"the new build is whole, in {staging}" + (f"; the old one is in {old}" if old else ""))
    if old:
        shutil.rmtree(old, ignore_errors=True)
        if old.exists():
            print(f"web_publish: warning: some of the earlier build could not be deleted: {old}")


def rename_folder(src: Path, dest: Path, state: str) -> None:
    # (Windows refuses while a program has a file of the folder open: a scanner is done in a moment, a server that serves it is not)
    for attempt in range(10):
        try:
            src.rename(dest)
            return
        except OSError as e:
            error = e
            time.sleep(0.5)
    die(f"{src} could not be renamed to {dest.name} ({error}): {state}. Close what uses it (a server?) and rename it by hand")


def check_startup_record(consoles: list[str], listed: dict[str, dict], block_for) -> None:
    """Whether the start-up record is of this build, by the stage's own list and before anything is written: startup_set ends the tool when it
    is not, and it would do so again after an hour of compression"""
    files = {u: {"sha1": str(e.get("sha1", "")).lower(), "size": int(e.get("size", 0)), "bs": block_for(u)} for u, e in listed.items()}
    if all(f["sha1"] for f in files.values()):
        with contextlib.redirect_stdout(io.StringIO()):
            startup_set(consoles, files)


def build(args) -> None:
    stage = Path(args.stage).resolve()
    final = out = Path(args.out).resolve()
    part, bs = args.part_size, args.block_size
    if bs < 4 * KIB or bs > part:
        die(f"--block-size {bs} must be at least 4 KiB and at most --part-size {part}")
    if part > GITHUB_HARD_LIMIT:
        print(f"web_publish: warning: --part-size {part} is over GitHub's 100 MB file limit")
    for name in ("index.html", "wasm-cache.json", "wasm-manifest.json"):
        if not (stage / name).is_file():
            die(f"{stage} is not a packaged Wasm stage: no {name}")
    if out == stage or stage in out.parents or out in stage.parents:
        die("--out must be outside the stage, and the stage outside --out")
    if out.exists() and any(out.iterdir()):
        if not args.force or not (out / "ondemand.json").is_file():
            die(f"{out} exists and is not empty (--force replaces a folder this tool wrote: one with ondemand.json)")
    # per-file block sizes (--block-size-for REGEX=SIZE): a container whose reads are small and scattered (the presets' thumbnails sit
    # between their packages) costs a whole block per read; the worker keeps a block size per file (ondemand.json files[].bs)
    sized = []
    for item in args.block_size_for:
        pattern, sep, size_text = item.rpartition("=")
        if not sep or not pattern:
            die(f"--block-size-for {item!r}: REGEX=SIZE (for example pakchunk1-Wasm.ucas=64KiB)")
        size = parse_size(size_text)
        if size < 4 * KIB or size > part:
            die(f"--block-size-for {item!r}: the size must be at least 4 KiB and at most --part-size")
        sized.append((re.compile(pattern), size))

    def block_for(url: str) -> int:
        for rx, size in sized:
            if rx.search(url):
                return size
        return bs

    worker = Path(args.sw).resolve() if args.sw else Path(__file__).resolve().parent.parent / "Web" / "sw_ondemand.js"
    if not worker.is_file():
        die(f"no worker script at {worker} (--sw)")
    listing = json.loads((stage / "wasm-cache.json").read_text(encoding="utf-8"))
    if not isinstance(listing, list):
        die("wasm-cache.json is not a file list (the kill switch {\"sw\": \"off\"}?): nothing to publish on demand")
    listed: dict[str, dict] = {}
    for entry in listing:
        listed[safe_rel(entry["url"])] = entry
    if args.startup:
        check_startup_record(args.startup, listed, block_for)
    # (at most what the stage holds, and once more the largest file: each is encoded beside the data files it goes into)
    sizes = [int(e.get("size", 0)) for e in listed.values()]
    out = start_staging(final, sum(sizes) * 2 + 100 * MIB)

    # the page's own files: everything the list does not name, without .br siblings and the stock worker
    page_files, skipped_br, stale = [], 0, []
    for path in sorted(stage.rglob("*")):
        if not path.is_file():
            continue
        rel = rel_posix(path, stage)
        if rel in listed or rel == "sw.js":
            continue
        if rel.endswith(".br"):
            skipped_br += 1
            continue
        if "/" in rel and rel.lower().endswith(STALE_SUFFIXES):
            # data the page's list does not name: left in the stage by an earlier build (a renamed container, a shader archive of
            # a tier or a webcam network the build no longer has). No visitor reads it; copied, it would be uploaded with the build
            stale.append((rel, path.stat().st_size))
            continue
        if rel in ("ondemand.json",) or rel.startswith(PACK_DIR + "/"):
            die(f"the stage already has {rel}: is it a published folder?")
        dest = out / rel
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(path, dest)
        page_files.append(rel)
    worker_text = worker.read_text(encoding="utf-8")
    if args.dev_hooks:
        # the worker's development test hook (?mwhdev_block=...): only in a build made for tests, never in one for visitors
        worker_text, n = re.subn(r"^const DEV_HOOKS = false;$", "const DEV_HOOKS = true;", worker_text, count=1, flags=re.M)
        if not n:
            die(f"{worker} has no 'const DEV_HOOKS = false;' line to turn the test hook on (--dev-hooks)")
    (out / "sw.js").write_text(worker_text, encoding="utf-8", newline="\n")
    if args.inject_isolation:
        # a host that cannot send COOP/COEP (GitHub Pages): the page registers sw.js?isolate=1, which adds them (PageContract.md,
        # "Isolation fallback"; the project setting bInjectIsolationHeaders writes the same meta at packaging)
        page = out / "index.html"
        text = page.read_text(encoding="utf-8")
        new, n = re.subn(r'(<meta\s+name="ue-sw-isolation"\s+content=")[^"]*(")', r"\g<1>1\g<2>", text, count=1)
        if not n:
            die("index.html has no <meta name=\"ue-sw-isolation\"> to set")
        page.write_text(new, encoding="utf-8")
    if args.page_meta:
        set_page_metas(out / "index.html", args.page_meta)
    if args.notices:
        add_notices(out, args.notices)
    if args.cover_note:
        add_cover_note(out / "index.html", args.cover_note, bool(args.notices))
    if args.cover_script:
        add_cover_script(out, Path(args.cover_script))
    if args.storage_script:
        add_storage_script(out, Path(args.storage_script))
    if args.gpu_script:
        add_gpu_script(out, Path(args.gpu_script))
    if args.tier_feature:
        add_tier_features(out / "wasm-tiers.json", args.tier_feature)

    # the codec: zstd (a better ratio than deflate on the model files, the shader archive and the module; the worker decodes it in
    # JavaScript) where node has it, else raw deflate (the browser's own decoder)
    zstd = None
    if args.compress != "none" and args.codec != "deflate":
        node = find_node()
        if node:
            zstd = {"node": node, "level": args.zstd_level, "min_saving": args.zstd_min_saving, "threads": args.jobs * 2,
                    "shuffles": sorted({0, *(args.zstd_shuffle if args.zstd_shuffle is not None else [2, 4])})}
        elif args.codec == "zstd":
            die("--codec zstd needs node 22.15 or later (zstd in node:zlib) on the PATH or in NODE")
        else:
            print("web_publish: warning: no node with zstd (22.15 or later): the files are stored as raw deflate")
    store_raw = re.compile(args.store_raw) if args.store_raw else None

    # the game files as blocks
    tmpdir = Path(tempfile.mkdtemp(prefix=".od-", dir=out))
    encoded: list[Encoded] = []
    try:
        with ThreadPoolExecutor(max_workers=args.jobs) as pool:
            for url in sorted(listed):
                src = stage / url
                if not src.is_file():
                    die(f"wasm-cache.json lists {url}, which the stage does not have")
                e = encode(url, listed[url], src, block_for(url), args.compress, args.min_saving, args.level, pool, tmpdir, zstd, store_raw)
                encoded.append(e)
                if args.verbose:
                    print(f"  {url}: {e.size} bytes, {len(e.crcs)} blocks, stored {e.stored}"
                          f"{' (' + e.z + (f', {e.sh} byte planes' if e.sh else '') + ')' if e.z else ''}")

        data = DataWriter(out)
        packs: list[Encoded] = [e for e in encoded if args.pack_below and 0 < e.stored < args.pack_below]
        for e in encoded:
            if e in packs or e.size == 0:
                continue
            name = e.url + (".odz" if e.z else "")
            if e.stored <= part:
                index = data.add(name, lambda f, h, e=e: copy_span(e.source, 0, e.stored, f, h))
                e.segs = [[index, 0, e.stored]]
                continue
            # parts, cut at block boundaries: no block lies in two parts
            at, k = 0, 0
            i = 0
            while i < len(e.stored_sizes):
                start, length = at, 0
                while i < len(e.stored_sizes) and length + e.stored_sizes[i] <= part:
                    length += e.stored_sizes[i]
                    i += 1
                index = data.add(f"{name}.p{k:03d}", lambda f, h, s=start, n=length, e=e: copy_span(e.source, s, n, f, h))
                e.segs.append([index, 0, length])
                at += length
                k += 1
        # packs: small files one after another (by path, so a folder's files stay together), a new pack at --part-size
        pack: list[Encoded] = []
        def flush():
            if not pack:
                return
            members = list(pack)
            def write(f, h):
                for m in members:
                    copy_span(m.source, 0, m.stored, f, h)
            index = data.add(f"{PACK_DIR}/pack-{sum(1 for d in data.files if d['url'].startswith(PACK_DIR + '/')):03d}.bin", write)
            off = 0
            for m in members:
                m.segs = [[index, off, m.stored]]
                off += m.stored
            pack.clear()
        for e in packs:
            if sum(m.stored for m in pack) + e.stored > part:
                flush()
            pack.append(e)
        flush()
    finally:
        shutil.rmtree(tmpdir, ignore_errors=True)

    files = {}
    for e in encoded:
        f = {"size": e.size, "sha1": e.sha1, "bs": e.bs, "crc": "".join(f"{c:08x}" for c in e.crcs), "segs": e.segs}
        if e.z:
            f["z"] = e.z
            f["c"] = e.stored_sizes
            if e.sh:
                f["sh"] = e.sh
        # read-ahead for loose files only: an IoStore container's or a pak's reader jumps between assets (and batches its own
        # reads), so blocks past a read there would be another asset's
        ra_blocks = args.readahead // e.bs
        if ra_blocks > 1 and len(e.crcs) > 2 and not e.url.lower().endswith(CONTAINER_SUFFIXES):
            f["ra"] = ra_blocks
        files[e.url] = f
    build_id = hashlib.sha1("\n".join(f"{u} {f['sha1']} {f['size']}" for u, f in sorted(files.items())).encode()).hexdigest()
    base = args.data_base_url or ""
    if base and not base.endswith("/"):
        base += "/"
    manifest = {"format": FORMAT, "tool": TOOL, "id": build_id, "base": base, "block": bs,
                "data": data.files, "files": files}
    if args.link_size:
        set_link_sizes(out / "index.html", args.link_size, encoded)
    if args.startup:
        set_startup(manifest, args.startup)
    if args.groups:
        manifest["groups"] = load_groups(args.groups, files)
    (out / "ondemand.json").write_text(json.dumps(manifest, separators=(",", ":")), encoding="utf-8")

    # the page's list: the same files and sha1s; the files the worker does not load whole are tagged "late" so the page's
    # download bar counts only what is read whole at the start (the game's script and module), and "br" is each file's
    # stored size (what crosses the wire), as the page reads it for its byte counts
    by_url = {e.url: e for e in encoded}
    lines = []
    for entry in listing:
        entry = dict(entry)
        e = by_url[safe_rel(entry["url"])]
        entry["br"] = e.stored if e.z else 0
        if args.tag_late and not CODE_RE.search("/" + e.url):
            entry["late"] = True
        lines.append("  " + json.dumps(entry))
    (out / "wasm-cache.json").write_text("[\n" + ",\n".join(lines) + "\n]\n", encoding="utf-8")

    biggest = max(data.files, key=lambda d: d["size"]) if data.files else None
    raw_total = sum(e.size for e in encoded)
    stored_total = sum(e.stored for e in encoded)
    print(f"web_publish: {final}")
    print(f"  page: {len(page_files) + 1} files (sw.js replaced by {worker.name}; {skipped_br} .br siblings left out)")
    if stale:
        print(f"  left out: {len(stale)} data files the page's list does not name ({mib(sum(n for _, n in stale))}, from an earlier build in the stage)")
    print(f"  game files: {len(encoded)}, {mib(raw_total)}; stored {mib(stored_total)} "
          f"({sum(1 for e in encoded if e.z == 'deflate-raw')} deflate, {sum(1 for e in encoded if e.z == 'zstd')} zstd "
          f"({sum(1 for e in encoded if e.sh)} with byte planes), {sum(1 for e in encoded if len(e.segs) > 1)} split, {len(packs)} packed)")
    if biggest:
        print(f"  data files: {len(data.files)}, largest {biggest['url']} {mib(biggest['size'])} (limit {mib(part)})")
    print(f"  base: {manifest['base'] or '(beside the page)'}")
    if biggest and biggest["size"] > part:
        die("a data file is over --part-size")
    if args.verify:
        verify(out)
    finish_staging(out, final)


def load_groups(path: str, files: dict) -> dict:
    """--groups: {name: [[path, offset, length], ...]}; every span must lie in a listed file"""
    try:
        groups = json.loads(Path(path).read_text(encoding="utf-8"))
    except (OSError, ValueError) as e:
        die(f"--groups {path}: {e}")
    if isinstance(groups, dict) and "groups" in groups and isinstance(groups["groups"], dict):
        groups = groups["groups"]
    if not isinstance(groups, dict):
        die(f"--groups {path}: not a {{name: spans}} object")
    out, spans_n, dropped = {}, 0, 0
    for name, spans in groups.items():
        keep = []
        for s in spans if isinstance(spans, list) else []:
            if not (isinstance(s, list) and len(s) == 3 and isinstance(s[1], int) and isinstance(s[2], int)):
                die(f"--groups {path}: {name}: a span is [path, offset, length], not {s!r}")
            f = files.get(s[0])
            if not f or s[1] < 0 or s[2] <= 0 or s[1] + s[2] > f["size"]:
                dropped += 1
                continue
            keep.append([s[0], s[1], s[2]])
        if keep:
            out[name] = keep
            spans_n += len(keep)
    print(f"  groups: {len(out)} ({spans_n} spans{f'; {dropped} outside the listed files left out' if dropped else ''})")
    return out


def set_page_metas(page: Path, metas: list[str]) -> None:
    """--page-meta NAME=VALUE: a page setting the project's packaging settings have no key for (PageContract.md lists them all),
    e.g. ue-desktop-tiers=0.42=Cinematic; the tag's value is replaced, or the tag added to the head"""
    text = page.read_text(encoding="utf-8")
    for item in metas:
        name, sep, value = item.partition("=")
        if not sep or not re.fullmatch(r"ue-[a-z0-9-]+", name):
            die(f"--page-meta {item!r}: NAME=VALUE with a ue-... name")
        tag = f'<meta name="{name}" content="{html.escape(value, quote=True)}">'
        text, n = re.subn(r'<meta\s+name="' + re.escape(name) + r'"\s+content="[^"]*">', lambda m: tag, text, count=1)
        if not n:
            text = text.replace("</head>", tag + "\n</head>", 1)
        print(f"  page: <meta name=\"{name}\"> = {value!r}")
    page.write_text(text, encoding="utf-8")


def set_link_sizes(page: Path, items: list[str], encoded: list) -> None:
    """--link-size NAME=REGEX: a page setting with the bytes that cross the link for the files REGEX names, as this publish stores them (what the
    page says of a download before it starts is then this build's own size, not a number written in the text once)"""
    metas = []
    for item in items:
        name, sep, pattern = item.partition("=")
        if not sep or not pattern:
            die(f"--link-size {item!r}: NAME=REGEX")
        rx = re.compile(pattern)
        hit = [e for e in encoded if rx.search(e.url)]
        if not hit:
            die(f"--link-size {item!r}: no file of the build")
        metas.append(f"{name}={sum(e.stored for e in hit)}")
        print(f"  {name}: {len(hit)} files, {mib(sum(e.stored for e in hit))} on the link ({mib(sum(e.size for e in hit))} unpacked)")
    set_page_metas(page, metas)


def add_notices(out: Path, notices: Path) -> None:
    """--notices FILE: the credits and licences of all the build ships, after the line the engine's packaging writes into the page's NOTICES.txt"""
    if not notices.is_file():
        die(f"--notices: {notices} is not a file")
    page = out / "NOTICES.txt"
    own = page.read_text(encoding="utf-8").strip() if page.is_file() else ""
    page.write_text((own + "\n\n" if own else "") + notices.read_text(encoding="utf-8").strip() + "\n", encoding="utf-8", newline="\n")
    print(f"  page: NOTICES.txt has the text of {notices.name}")


def add_cover_note(page: Path, text: str, notices: bool = False) -> None:
    """--cover-note TEXT: one line under the title of the page's cover, and on its end and error cards (an unofficial port says so
    wherever a visitor lands), with a link to the notices if the build has them. Each place is found in the template's markup by its id;
    a template that changed fails here instead of publishing a page without the line"""
    html_text = page.read_text(encoding="utf-8")
    note = html.escape(text, quote=False)
    if notices:
        note += ' <a href="NOTICES.txt" target="_blank" rel="noopener" style="color:inherit">Credits and licences</a>'
    spots = (
        ("cover", r'(<h1 id="cover-title">[^<]*</h1>)', r'\1\n      <p class="sub" id="cover-note">' + note + '</p>'),
        ("end card", r'(<p class="sub" id="ended-sub"[^>]*>[^<]*</p>)', r'\1<p class="sub" id="ended-note">' + note + '</p>'),
        ("error card", r'(<div class="row" id="error-fix")', '<p class="sub" id="error-note">' + note + r'</p>\1'),
    )
    for name, pattern, repl in spots:
        html_text, n = re.subn(pattern, lambda m, r=repl: m.expand(r), html_text, count=1)
        if not n:
            die(f"--cover-note: index.html has no {name} to put the line on")
    page.write_text(html_text, encoding="utf-8")
    print(f"  page: cover, end card and error card carry {text!r}")


def add_cover_script(out: Path, script: Path) -> None:
    """--cover-script FILE: the project's script for the cover's progress bar (Web/mwh-cover.js), copied beside the page and loaded
    after the page's own loader, so it can replace the page's bar function. The template is found by its loader's script tag; a
    template that changed fails here instead of publishing a page that never loads it"""
    if not script.is_file():
        die(f"--cover-script: {script} is not a file")
    shutil.copyfile(script, out / script.name)
    page = out / "index.html"
    text = page.read_text(encoding="utf-8")
    tag = f'<script src="{script.name}"></script>'
    if tag in text:
        return
    text, n = re.subn(r'(<script src="wasm-loader\.js"></script>)', lambda m: m.group(1) + "\n" + tag, text, count=1)
    if not n:
        die('--cover-script: index.html has no <script src="wasm-loader.js"> to load the script after')
    # the cover's step list (its figures are the module's alone, its lines the developers') is hidden from the first paint; the script
    # shows it again only for a page without the data worker's plan (class mwh-steps on the root element). A browser the page stops at
    # (no WebGPU: the error card inside the cover, class unsupported) shows neither the list nor the card's own copy of the cover's line
    style = ('<style id="mwh-cover-style">html:not(.mwh-steps) #steps{visibility:hidden}'
             '#cover.unsupported #steps,#cover.unsupported #error-note{display:none}</style>')
    if style not in text:
        text, n = re.subn(r'(</head>)', lambda m: style + "\n" + m.group(1), text, count=1)
        if not n:
            die("--cover-script: index.html has no </head> to put the step list's style in")
    page.write_text(text, encoding="utf-8")
    print(f"  page: the cover's progress bar is {script.name}")


def add_storage_script(out: Path, script: Path) -> None:
    """--storage-script FILE: the project's storage choice (Web/mwh-storage.js: nothing is stored before the visitor chooses; a check box on
    the cover, Delete downloaded data), copied beside the page and loaded right after the page's start gate (wasm-gate.js), where it puts
    the choice into window.ueStartGate, the promise the loader waits for before it registers the worker. A template that changed fails
    here instead of publishing a page that stores without asking"""
    if not script.is_file():
        die(f"--storage-script: {script} is not a file")
    shutil.copyfile(script, out / script.name)
    page = out / "index.html"
    text = page.read_text(encoding="utf-8")
    tag = f'<script src="{script.name}"></script>'
    if tag in text:
        return
    text, n = re.subn(r'(<script src="wasm-gate\.js"></script>)', lambda m: m.group(1) + "\n" + tag, text, count=1)
    if not n:
        die('--storage-script: index.html has no <script src="wasm-gate.js"> to load the script after')
    page.write_text(text, encoding="utf-8")
    print(f"  page: the storage choice is {script.name}")


def add_gpu_script(out: Path, script: Path) -> None:
    """--gpu-script FILE: the project's WebGPU memory script (Web/mwh-gpu.js: the RHI's one-shot buffers destroyed once their command
    buffers are submitted, not left to the garbage collector), copied beside the page and loaded before the page's own scripts, so
    its wrappers of the WebGPU prototypes are in place before any device exists. A template that changed fails here"""
    if not script.is_file():
        die(f"--gpu-script: {script} is not a file")
    shutil.copyfile(script, out / script.name)
    page = out / "index.html"
    text = page.read_text(encoding="utf-8")
    tag = f'<script src="{script.name}"></script>'
    if tag in text:
        return
    text, n = re.subn(r'(<script src="wasm-harness\.js"></script>)', lambda m: tag + "\n" + m.group(1), text, count=1)
    if not n:
        die('--gpu-script: index.html has no <script src="wasm-harness.js"> to load the script before')
    page.write_text(text, encoding="utf-8")
    print(f"  page: the WebGPU one-shot buffers are {script.name}")


def add_tier_features(tiers_file: Path, items: list[str]) -> None:
    """--tier-feature TIER=FEATURE: a WebGPU feature the page must find on the adapter before it picks that renderer tier
    (wasm-tiers.json "requirements", which the page's wasm-compat.js tierShortfall reads), for a feature the project's content
    needs beyond the engine's own list (the hair strands' float32-blendable on the desktop tier, SM5). TIER: SM5 or ES3_1_DEFERRED"""
    if not tiers_file.is_file():
        die(f"--tier-feature: the stage has no {tiers_file.name} (a forward-only stage)")
    tiers = json.loads(tiers_file.read_text(encoding="utf-8"))
    for item in items:
        tier, sep, feature = item.partition("=")
        if not sep or tier not in ("SM5", "ES3_1_DEFERRED") or not re.fullmatch(r"[a-z0-9-]+", feature):
            die(f"--tier-feature {item!r}: SM5=<feature> or ES3_1_DEFERRED=<feature>")
        need = tiers.setdefault("requirements", {}).setdefault(tier, {})
        features = need.setdefault("features", [])
        if feature not in features:
            features.append(feature)
        print(f"  page: wasm-tiers.json {tier} needs {feature}")
    tiers_file.write_text(json.dumps(tiers), encoding="utf-8")


def startup_set(consoles: list[str], files: dict) -> list:
    """The blocks a start read, in the order it first read them: per console log (a run_page run of this worker), its last
    'SW OD STARTUP {json}' line (the fullest: the worker logs one at the page's ready release and one at the game's mark); several
    logs are joined in their order, each adding the blocks the ones before did not have. A file whose sha1 changed since the
    recorded run is left out. Returns [[path, first block, last block], ...]"""
    seen: dict[str, set] = {}
    order: list[list] = []
    found = 0
    dropped = 0   # recorded blocks of files that are not in this build any more (their sha1 changed, or the file is gone)
    for name in consoles:
        records = startup_records(name)
        if not records:
            continue
        found += 1
        for path, blocks, ours in record_spans(records[-1], files):
            if not ours:
                dropped += len(blocks)
                continue
            have = seen.setdefault(path, set())
            for i in blocks:
                if i in have:
                    continue
                have.add(i)
                if order and order[-1][0] == path and order[-1][2] == i - 1:
                    order[-1][2] = i
                else:
                    order.append([path, i, i])
    if not found:
        die(f"no 'SW OD STARTUP' line in {', '.join(consoles)} (a run of this worker up to the game's ready signal)")
    total = sum(b - a + 1 for _, a, b in order)
    print(f"  start-up set: {total} blocks in {len(seen)} files, {len(order)} spans in read order, from {found} recorded start(s)")
    if dropped:
        # a record of another build's files (the sha1 of a container changed with the content): the list would cover a part of what
        # a start reads, and the first view slips by the rest (one such list covered 220 of 355 blocks and the first view
        # took 68 s instead of 52). Record again from a cold visit of this build (Tools/record_startup.ps1)
        share = dropped / (dropped + total)
        print(f"  start-up set: {dropped} recorded blocks belong to files this build does not have ({share:.0%} of the record)")
        if share > 0.05:
            die("the start-up record is from another build (over 5 % of its blocks are of files that changed): record a cold visit of "
                "this build and use that (Tools/record_startup.ps1)")
    return order


def startup_records(console: str) -> list[dict]:
    """The worker's 'SW OD STARTUP {json}' records in a run_page console log, in order (one at the page's ready release, the last at
    the game's first view)"""
    out = []
    for line in Path(console).read_text(encoding="utf-8", errors="replace").splitlines():
        at = line.find("SW OD STARTUP {")
        if at >= 0:
            out.append(json.loads(line[at + len("SW OD STARTUP "):]))
    return out


def record_spans(record: dict, files: dict):
    """A record's spans in read order as (path, block indices, ours): ours when the file is this build's (same sha1; the indices then
    clamped to it), else the indices as recorded"""
    spans = record.get("__order")
    if not isinstance(spans, list):   # (an older worker's record: per file, in path order)
        spans = [[p, a, b] for p, r in sorted(record.items()) if isinstance(r, dict) for a, b in r.get("blocks", [])]
    for path, a, b in spans:
        f, r = files.get(path), record.get(path)
        if not f or not isinstance(r, dict) or r.get("sha1") != f["sha1"]:
            yield path, range(a, b + 1), False
            continue
        n = (f["size"] + f["bs"] - 1) // f["bs"]
        yield path, range(max(0, a), min(n - 1, b) + 1), True


def listed_blocks(startup: list) -> set:
    """A list's start-up set [[path, first, last], ...] as (path, block) pairs"""
    return {(p, i) for p, a, b in startup for i in range(a, b + 1)}


def set_startup(manifest: dict, consoles: list[str]) -> None:
    """The list's start-up set from recorded runs, and the share of its bytes the engine was ready after (when known)"""
    files = manifest["files"]
    manifest["startup"] = startup_set(consoles, files)
    share = startup_ready_share(consoles, files, listed_blocks(manifest["startup"]))
    if share > 0.05:
        manifest["startup_ready"] = share
        print(f"  start-up set: the engine was ready after {share:.0%} of its bytes (the cover's bar fills over those)")
    else:
        manifest.pop("startup_ready", None)


def recorded_blocks(console: str, files: dict) -> set:
    """The (path, block) pairs a recorded start read (the last 'SW OD STARTUP' line of a run_page console log), for the files whose
    sha1 is this build's"""
    records = startup_records(console)
    if not records:
        die(f"no 'SW OD STARTUP' line in {console}")
    return {(path, i) for path, blocks, ours in record_spans(records[-1], files) if ours for i in blocks}


def startup_ready_share(consoles: list[str], files: dict, listed) -> float:
    """The share of the start-up set's bytes a start had read when the cover lifted: per console log, the spans its LAST 'SW OD STARTUP'
    line counts to the first picture ("__picture": the start's character before her models), else the blocks of its FIRST line (the worker
    logs one at the page's ready release, the last at the game's first view), over the set's. The cover's bar reaches full when these
    bytes are in (Web/mwh-cover.js); 0 when no log has both"""
    shares = []
    for name in consoles:
        records = startup_records(name)
        if not records:
            continue
        last = records[-1]
        early = {**last, "__order": last["__order"][:last["__picture"]]} if last.get("__picture") else records[0]
        got = {(path, i) for path, blocks, ours in record_spans(early, files) if ours for i in blocks if (path, i) in listed}
        total = stored_bytes(files, listed)
        if total:
            shares.append(stored_bytes(files, got) / total)
    return round(sum(shares) / len(shares), 3) if shares else 0.0


def stored_bytes(files: dict, blocks) -> int:
    """What a set of (path, block) pairs costs on the wire (compressed blocks at their stored size)"""
    total = 0
    for path, i in blocks:
        f = files[path]
        total += f["c"][i] if f.get("z") else min(f["bs"], f["size"] - i * f["bs"])
    return total


def startup(args) -> None:
    """'startup': (re)writes a published folder's start-up set from run_page console logs, in place (the data files and the
    list's id do not change: the set only decides what the worker fetches first). With --verify CONSOLE (a cold visit of this build
    made after the set was written) it also checks that the set covers what that visit read before its first view, and fails when
    more than --max-uncovered of those blocks are not in it"""
    root = Path(args.published).resolve()
    path = root / "ondemand.json"
    if not path.is_file():
        die(f"{root} has no ondemand.json")
    manifest = json.loads(path.read_text(encoding="utf-8"))
    if args.clear:
        manifest.pop("startup", None)
        print("  start-up set: none")
    elif args.console:
        set_startup(manifest, args.console)
    listed = listed_blocks(manifest.get("startup", []))
    if listed:
        print(f"  start-up set: {len(listed)} blocks, {mib(stored_bytes(manifest['files'], listed))} stored")
    if args.verify:
        read = recorded_blocks(args.verify, manifest["files"])
        missing = read - listed
        share = len(missing) / max(1, len(read))
        print(f"  verify: that visit read {len(read)} blocks ({mib(stored_bytes(manifest['files'], read))}) before its first view; "
              f"{len(missing)} ({share:.1%}, {mib(stored_bytes(manifest['files'], missing))}) are not in the set")
        if share > args.max_uncovered:
            die(f"the start-up set misses {share:.1%} of what a cold visit reads before the first view (over {args.max_uncovered:.0%}): "
                "record again from a cold visit of this build")
    path.write_text(json.dumps(manifest, separators=(",", ":")), encoding="utf-8")
    print(f"web_publish: {path}")


def read_file_through_layout(root: Path, manifest: dict, url: str, zdec: ZstdDecoder | None = None):
    """Yield a game file's blocks from its data files, decoded and checked (the worker's reading, in Python; a zstd block is
    decoded by zdec, a ZstdDecoder)"""
    f = manifest["files"][url]
    data = manifest["data"]
    bs, size = f["bs"], f["size"]
    n = (size + bs - 1) // bs
    sizes = f["c"] if f.get("z") else [min(bs, size - i * bs) for i in range(n)]
    stream = []
    for index, off, length in f["segs"]:
        stream.append((root / data[index]["url"], off, length))
    handles = {}
    try:
        seg, seg_used = 0, 0
        for i in range(n):
            need, chunks = sizes[i], []
            while need:
                path, off, length = stream[seg]
                fh = handles.get(path) or handles.setdefault(path, open(path, "rb"))
                take = min(need, length - seg_used)
                fh.seek(off + seg_used)
                chunks.append(fh.read(take))
                need -= take
                seg_used += take
                if seg_used == length:
                    seg, seg_used = seg + 1, 0
            stored = b"".join(chunks)
            own = min(bs, size - i * bs)
            block = stored
            if f.get("z") and len(stored) < own:
                if f["z"] == "zstd":
                    if zdec is None:
                        raise ValueError(f"{url}: a zstd file needs a ZstdDecoder to be read back")
                    block = zdec.decode(stored, own, f.get("sh", 0))
                else:
                    block = zlib.decompress(stored, -15)
            if len(block) != own or (zlib.crc32(block) & 0xFFFFFFFF) != int(f["crc"][i * 8:i * 8 + 8], 16):
                raise ValueError(f"{url}: block {i} does not decode to its listed bytes")
            yield block
    finally:
        for fh in handles.values():
            fh.close()


def verify(root: Path) -> None:
    manifest = json.loads((root / "ondemand.json").read_text(encoding="utf-8"))
    for d in manifest["data"]:
        p = root / d["url"]
        if not p.is_file() or p.stat().st_size != d["size"]:
            die(f"verify: data file {d['url']} is missing or not {d['size']} bytes")
    zdec = None
    if any(f.get("z") == "zstd" for f in manifest["files"].values()):
        node = find_node()
        if not node:
            die("verify: the build has zstd files and no node with zstd (22.15 or later) is there to read them back")
        zdec = ZstdDecoder(node)
    try:
        for url, f in manifest["files"].items():
            h = hashlib.sha1()
            for block in read_file_through_layout(root, manifest, url, zdec):
                h.update(block)
            if h.hexdigest() != f["sha1"]:
                die(f"verify: {url} reads back as sha1 {h.hexdigest()}, listed {f['sha1']}")
    finally:
        if zdec:
            zdec.close()
    print(f"  verified: every game file reads back through ondemand.json to its listed sha1 ({len(manifest['files'])} files)")


# ------------------------------------------------------------------------------------------------------------------------------
# split, pin

def place(src: Path, dest: Path) -> None:
    dest.parent.mkdir(parents=True, exist_ok=True)
    try:
        os.link(src, dest)   # same volume: no second copy
    except OSError:
        shutil.copyfile(src, dest)


def split(args) -> None:
    src, page, data = Path(args.from_).resolve(), Path(args.page).resolve(), Path(args.data).resolve()
    manifest_path = src / "ondemand.json"
    if not manifest_path.is_file():
        die(f"{src} has no ondemand.json (not a build of this tool)")
    for folder in (page, data):
        if folder.exists() and any(folder.iterdir()):
            die(f"{folder} exists and is not empty")
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    data_urls = {d["url"] for d in manifest["data"]}
    n_page = n_data = 0
    for path in sorted(src.rglob("*")):
        if not path.is_file():
            continue
        rel = rel_posix(path, src)
        if rel in data_urls:
            place(path, data / rel)
            n_data += 1
        else:
            place(path, page / rel)
            n_page += 1
    if args.data_base_url is not None:
        pin_folder(page, args.data_base_url)
    print(f"web_publish: page {page} ({n_page} files), data {data} ({n_data} files)")


def pin_folder(page: Path, base: str) -> None:
    path = page / "ondemand.json"
    if not path.is_file():
        die(f"{page} has no ondemand.json")
    manifest = json.loads(path.read_text(encoding="utf-8"))
    if base and not base.endswith("/"):
        base += "/"
    manifest["base"] = base
    text = json.dumps(manifest, separators=(",", ":"))
    tmp = path.with_suffix(".json.tmp")
    tmp.write_text(text, encoding="utf-8")
    os.replace(tmp, path)
    print(f"web_publish: {path} now reads its data from {base or '(beside the page)'}")


def page_options(page: Path, isolation: bool, description: str | None) -> None:
    """pin --inject-isolation / --description: settings of the page file itself, for a host that cannot send COOP/COEP (GitHub Pages)
    and for a gallery that reads the page's <meta name="description"> (a custom thumbnail is named by <meta name="thumbnail">)"""
    index = page / "index.html"
    text = index.read_text(encoding="utf-8")
    if isolation:
        text, n = re.subn(r'(<meta\s+name="ue-sw-isolation"\s+content=")[^"]*(")', r"\g<1>1\g<2>", text, count=1)
        if not n:
            die("index.html has no <meta name=\"ue-sw-isolation\"> to set")
    if description is not None:
        if re.search(r'<meta\s+name="description"', text):
            die("index.html already has a description")
        tags = f'<meta name="description" content="{html.escape(description)}"><meta name="thumbnail" content="custom">'
        text, n = re.subn(r"(<title>[^<]*</title>)", lambda m: m.group(1) + tags, text, count=1)
        if not n:
            die("index.html has no <title> to put the description after")
    # (a new file: the page folder's files may be hard links to the publish's own, which must not change)
    tmp = index.with_suffix(".html.tmp")
    tmp.write_text(text, encoding="utf-8")
    os.replace(tmp, index)


def pin(args) -> None:
    pin_folder(Path(args.page).resolve(), args.data_base_url)
    if args.inject_isolation or args.description is not None:
        page_options(Path(args.page).resolve(), args.inject_isolation, args.description)


# ------------------------------------------------------------------------------------------------------------------------------
# swap-code

def code_hash(data: bytes) -> str:
    """The page list's "code" of a module: the sha1 of its sections without the data and the custom ones (the data hold the build time)"""
    if data[:4] != b"\0asm":
        die("the .wasm file is not a WebAssembly module")
    h, pos = hashlib.sha1(), 8
    while pos < len(data):
        section, pos = data[pos], pos + 1
        size = shift = 0
        while True:
            b = data[pos]
            pos += 1
            size |= (b & 0x7F) << shift
            shift += 7
            if not b & 0x80:
                break
        if section not in (0, 11):
            h.update(bytes([section]))
            h.update(data[pos:pos + size])
        pos += size
    return h.hexdigest()


def swap_code(args) -> None:
    page, out_page, out_data = Path(args.page).resolve(), Path(args.out_page).resolve(), Path(args.out_data).resolve()
    if not (page / "ondemand.json").is_file() or not (page / "wasm-cache.json").is_file():
        die(f"{page} has no ondemand.json and wasm-cache.json (the page's folder of a published build)")
    if not args.binaries and not args.web:
        die("swap-code: --binaries, --web or both")
    for folder in (out_page, out_data):
        if folder.exists() and any(folder.iterdir()):
            die(f"{folder} exists and is not empty")
    manifest = json.loads((page / "ondemand.json").read_text(encoding="utf-8"))
    listing = json.loads((page / "wasm-cache.json").read_text(encoding="utf-8"))
    files, data = manifest["files"], manifest["data"]
    urls = [u for u in files if CODE_RE.search("/" + u)] if args.binaries else []
    sources = {u: Path(args.binaries).resolve() / posixpath.basename(u) for u in urls}
    for u, src in sources.items():   # (all of them before anything is written)
        if not src.is_file():
            die(f"{src} is not there: build the module in the published configuration (Shipping)")
        if u in manifest.get("packed", {}) or len(files[u]["segs"]) != 1 or sum(1 for f in files.values() for s in f["segs"] if s[0] == files[u]["segs"][0][0]) != 1:
            die(f"{u} shares its data file or is split: publish the whole build")
    node = find_node()
    if urls and not node:
        die("swap-code needs node 22.15 or later (zstd in node:zlib) on the PATH or in NODE")
    shutil.copytree(page, out_page, dirs_exist_ok=True)
    out_data.mkdir(parents=True, exist_ok=True)
    tmpdir = Path(tempfile.mkdtemp(prefix=".od-", dir=out_data))
    try:
        for u, src in sources.items():
            old, index = files[u], files[u]["segs"][0][0]
            zstd = {"node": node, "level": 19, "min_saving": 0.05, "threads": max(2, min(16, os.cpu_count() or 2)), "shuffles": [0, 2, 4]}
            with ThreadPoolExecutor(max_workers=1) as pool:
                e = encode(u, {"size": src.stat().st_size}, src, old["bs"], "auto", 0.10, 6, pool, tmpdir, zstd)
            if e.stored > GITHUB_HARD_LIMIT:
                die(f"{u}: {mib(e.stored)} is over GitHub's limit for a file")
            writer = DataWriter(out_data)
            name = u + (".odz" if e.z else "")
            writer.add(name, lambda f, h, e=e: copy_span(e.source, 0, e.stored, f, h))
            data[index] = writer.files[0]
            new = {"size": e.size, "sha1": e.sha1, "bs": e.bs, "crc": "".join(f"{c:08x}" for c in e.crcs), "segs": [[index, 0, e.stored]]}
            if e.z:
                new.update({"z": e.z, "c": e.stored_sizes}, **({"sh": e.sh} if e.sh else {}))
            if "ra" in old:
                new["ra"] = old["ra"]
            files[u] = new
            blocks = len(e.crcs)
            if "startup" in manifest:   # (a shorter module: no start-up entry may name a block that is not there)
                manifest["startup"] = [[x[0], x[1], min(x[2], blocks - 1)] if x[0] == u else x for x in manifest["startup"] if x[0] != u or x[1] < blocks]
            for entry in listing:
                if entry["url"] == u:
                    entry.update(size=e.size, sha1=e.sha1, br=e.stored if e.z else 0)
                    if u.endswith(".wasm"):
                        entry["code"] = code_hash(src.read_bytes())
            print(f"web_publish: {u}: {mib(e.size)}, stored {mib(e.stored)} -> {out_data / name}")
    finally:
        shutil.rmtree(tmpdir, ignore_errors=True)
    if urls:
        manifest["id"] = hashlib.sha1("\n".join(f"{u} {f['sha1']} {f['size']}" for u, f in sorted(files.items())).encode()).hexdigest()
        (out_page / "ondemand.json").write_text(json.dumps(manifest, separators=(",", ":")), encoding="utf-8")
        (out_page / "wasm-cache.json").write_text("[\n" + ",\n".join("  " + json.dumps(x) for x in listing) + "\n]\n", encoding="utf-8")
        zdec = ZstdDecoder(node)
        try:
            for u in urls:
                h = hashlib.sha1()
                for block in read_file_through_layout(out_data, manifest, u, zdec):
                    h.update(block)
                if h.hexdigest() != files[u]["sha1"]:
                    die(f"{u} does not read back as it was built")
        finally:
            zdec.close()
        print(f"  read back through the new list: {len(urls)} files")
    if args.web:
        web = Path(args.web).resolve()
        for old in sorted(out_page.glob("*.js")):
            src = web / ("sw_ondemand.js" if old.name == "sw.js" else old.name)
            if src.is_file():
                text = src.read_bytes().replace(b"\r\n", b"\n")
                if text != old.read_bytes().replace(b"\r\n", b"\n"):
                    old.write_bytes(text)
                    print(f"web_publish: {old.name}: new")
    print(f"web_publish: page {out_page}; data files to upload: {sum(1 for p in out_data.rglob('*') if p.is_file())} in {out_data}")


# ------------------------------------------------------------------------------------------------------------------------------
# report

def console_epoch(console: Path | None, until: str | None) -> tuple[float, float] | None:
    """(console seconds, epoch seconds) of the first console line containing `until`. run_page.py stamps each line with its
    own clock ([  12.345]); the page logs its time origin (LOADTIME origin <epoch ms>) and LOADTIME <name> <page ms> lines, which
    tie that clock to the epoch the server log uses"""
    if not console or not until:
        return None
    origin, offsets, found = None, [], None
    for line in console.read_text(encoding="utf-8", errors="replace").splitlines():
        m = re.match(r"\[\s*([\d.]+)\]", line)
        if not m:
            continue
        t = float(m.group(1))
        o = re.search(r"LOADTIME origin (\d+)", line)
        if o:
            origin = int(o.group(1)) / 1000
            continue
        lt = re.search(r"LOADTIME [a-z_]+ (\d+)\b", line)
        if lt and origin is not None:
            offsets.append(origin + int(lt.group(1)) / 1000 - t)
        if found is None and until in line:
            found = t
    if found is None or not offsets:
        return None
    offsets.sort()
    return found, found + offsets[len(offsets) // 2]


def report(args) -> None:
    root = Path(args.root).resolve()
    records = [json.loads(line) for line in Path(args.log).read_text(encoding="utf-8").splitlines() if line.strip()]
    if not records:
        die("the log is empty")
    t_start = min(r["t0"] for r in records)
    manifest = None
    if (root / "ondemand.json").is_file():
        manifest = json.loads((root / "ondemand.json").read_text(encoding="utf-8"))
    console = Path(args.console) if args.console else None
    until = console_epoch(console, args.until)
    until_s, until_epoch = until if until else (None, None)
    per_path: dict[str, dict] = {}
    total = before = 0
    for r in records:
        path = r["path"].lstrip("/")
        p = per_path.setdefault(path, {"requests": 0, "bytes": 0, "whole": 0, "ranges": [], "enc": set()})
        p["requests"] += 1
        p["bytes"] += r["bytes"]
        if r.get("enc"):
            p["enc"].add(r["enc"])
        if r.get("range"):
            p["ranges"].append((r["t0"] - t_start, r["range"], r["bytes"]))
        elif r["method"] == "GET":
            p["whole"] += 1
        total += r["bytes"]
        if until_epoch is not None and r["t1"] <= until_epoch:
            before += r["bytes"]
    out: dict = {"total_bytes": total, "requests": len(records), "files": {}}
    if until_s is not None:
        out["bytes_until"] = {"text": args.until, "console_s": until_s, "bytes": before}
    print(f"report: {len(records)} responses, {total} bytes ({mib(total)})"
          + (f"; {mib(before)} by '{args.until}' ({until_s:.1f} s)" if until_s is not None else ""))
    data_index = {d["url"]: i for i, d in enumerate(manifest["data"])} if manifest else {}
    page_bytes = sum(p["bytes"] for path, p in per_path.items() if path not in data_index)
    rows = sorted(per_path.items(), key=lambda kv: -kv[1]["bytes"])
    print(f"{'bytes':>12} {'req':>5} {'whole':>5}  path [size on the host]")
    for path, p in rows:
        size = (root / path).stat().st_size if (root / path).is_file() else 0
        mark = " (whole GET)" if p["whole"] and size > 1 * MIB else ""
        enc = f" enc={','.join(sorted(p['enc']))}" if p["enc"] else ""
        print(f"{p['bytes']:>12} {p['requests']:>5} {p['whole']:>5}  {path} [{size}]{enc}{mark}")
        out["files"][path] = {"bytes": p["bytes"], "requests": p["requests"], "whole_gets": p["whole"], "size": size,
                              "encodings": sorted(p["enc"])}
    if manifest:
        # bytes per game file: each data range attributed to the files whose segments it overlaps
        owners: dict[int, list] = {}
        for url, f in manifest["files"].items():
            for index, off, length in f["segs"]:
                owners.setdefault(index, []).append((off, off + length, url, f))
        per_game: dict[str, int] = {}
        crossings = []
        for path, p in per_path.items():
            if path not in data_index:
                continue
            index = data_index[path]
            spans = [(0, manifest["data"][index]["size"])] if p["whole"] else []
            for _, rng, _ in p["ranges"]:
                m = re.fullmatch(r"bytes=(\d+)-(\d+)", rng or "")
                if m:
                    spans.append((int(m.group(1)), int(m.group(2)) + 1))
            for a, b in spans:
                for off, end, url, f in owners.get(index, []):
                    overlap = min(b, end) - max(a, off)
                    if overlap > 0:
                        per_game[url] = per_game.get(url, 0) + overlap
        # a read across a part boundary: a request that ends a part and one that starts the next part of the same file
        for url, f in manifest["files"].items():
            if len(f["segs"]) < 2:
                continue
            for (i1, o1, l1), (i2, o2, _) in zip(f["segs"], f["segs"][1:]):
                p1, p2 = manifest["data"][i1]["url"], manifest["data"][i2]["url"]
                ends = [(t, rng) for t, rng, _ in per_path.get(p1, {}).get("ranges", []) if rng and rng.endswith(f"-{o1 + l1 - 1}")]
                starts = [(t, rng) for t, rng, _ in per_path.get(p2, {}).get("ranges", []) if rng and rng.startswith(f"bytes={o2}-")]
                for t1, r1 in ends:
                    for t2, r2 in starts:
                        if abs(t2 - t1) < 2.0:
                            crossings.append({"file": url, "from": f"{p1} {r1}", "to": f"{p2} {r2}", "t": round(t1, 3)})
        print("\nbytes fetched per game file (stored bytes, from the data ranges above):")
        print(f"{'fetched':>12} {'size':>12} {'stored':>12}  file")
        for url, f in sorted(manifest["files"].items()):
            stored = sum(s[2] for s in f["segs"])
            got = per_game.get(url, 0)
            print(f"{got:>12} {f['size']:>12} {stored:>12}  {url}{'  (not read)' if not got else ''}")
        out["game_files"] = {url: {"fetched": per_game.get(url, 0), "size": f["size"], "stored": sum(s[2] for s in f["segs"])}
                             for url, f in manifest["files"].items()}
        out["page_bytes"] = page_bytes
        out["data_bytes"] = total - page_bytes
        out["part_crossings"] = crossings
        print(f"\npage files {page_bytes} bytes, data files {total - page_bytes} bytes")
        if crossings:
            print(f"reads across a part boundary ({len(crossings)}):")
            for c in crossings[:20]:
                print(f"  {c['file']}: {c['from']}  ->  {c['to']}")
    if console:
        text = console.read_text(encoding="utf-8", errors="replace")
        od = [line for line in text.splitlines() if "SW OD STATS" in line]
        if od:
            print("\nworker: " + od[-1].split("SW OD ", 1)[1])
            out["worker_stats_line"] = od[-1].split("SW OD ", 1)[1]
    if args.json:
        Path(args.json).write_text(json.dumps(out, indent=1), encoding="utf-8")


# ------------------------------------------------------------------------------------------------------------------------------

def main(argv=None) -> None:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0], formatter_class=argparse.RawDescriptionHelpFormatter,
                                     epilog=__doc__.split("\n\n", 1)[1])
    sub = parser.add_subparsers(dest="command", required=True)
    b = sub.add_parser("build", help="a staged folder -> a publishable folder that loads on demand")
    b.add_argument("--stage", required=True, help="the packaged Wasm stage (index.html, wasm-cache.json, wasm-manifest.json)")
    b.add_argument("--out", required=True, help="the folder to write (must not exist, or be empty, or be an earlier build with --force)")
    b.add_argument("--part-size", type=parse_size, default=95 * MIB, help="largest data file (default 95MiB)")
    b.add_argument("--block-size", type=parse_size, default=1 * MIB, help="bytes per block, the unit of fetching and caching (default 1MiB)")
    b.add_argument("--compress", choices=("auto", "none"), default="auto",
                   help="auto: store a file's blocks compressed when that saves enough (--min-saving, --zstd-min-saving; default); none: as they are")
    b.add_argument("--codec", choices=("auto", "zstd", "deflate"), default="auto",
                   help="auto: zstd where node (22.15 or later) is there, else raw deflate; the worker decodes either (default auto)")
    b.add_argument("--min-saving", type=float, default=0.10, help="share of a file's bytes raw deflate must save (default 0.10)")
    b.add_argument("--level", type=int, default=6, help="zlib level (default 6)")
    b.add_argument("--zstd-level", type=int, default=19, help="zstd level (default 19)")
    b.add_argument("--zstd-min-saving", type=float, default=0.05, help="share of a file's bytes zstd must save (default 0.05: the worker's decoder costs time)")
    b.add_argument("--zstd-shuffle", type=int, action="append", default=None, metavar="N",
                   help="also try the file with its blocks split into N byte planes (repeatable; default 2 and 4: 16-bit and 32-bit "
                        "arrays), 0 is always tried; the smallest wins")
    b.add_argument("--store-raw", default=r"pakchunk\d+(?:optional)?-Wasm\.ucas$", metavar="REGEX",
                   help="files stored as they are without a compression trial (default: the game's IoStore containers, which Oodle already compressed; '' tries all)")
    b.add_argument("--pack-below", type=parse_size, default=0, help="pack files whose stored size is below this into shared data files (default 0: off)")
    b.add_argument("--readahead", type=parse_size, default=16 * MIB,
                   help="most bytes read ahead of a reader going through a loose file in order (default 16MiB; 0: none; never for .ucas, .utoc, .pak)")
    b.add_argument("--data-base-url", default=None, help="where the data files are (default: beside the page); see pin")
    b.add_argument("--startup", action="append", default=[], metavar="CONSOLE_LOG",
                   help="a run_page console.log of this worker (repeatable): the blocks that start read before ready become the "
                        "list's start-up set, loaded once the module has compiled")
    b.add_argument("--jobs", type=int, default=max(1, min(8, os.cpu_count() or 1)), help="compression threads")
    b.add_argument("--sw", default=None, help="the worker script to install as sw.js (default: ../Web/sw_ondemand.js beside this tool)")
    b.add_argument("--no-tag-late", dest="tag_late", action="store_false", help="leave wasm-cache.json's entries untagged")
    b.add_argument("--inject-isolation", action="store_true",
                   help="set index.html's ue-sw-isolation meta to 1 (a page host that cannot send COOP/COEP, such as GitHub Pages)")
    b.add_argument("--page-meta", action="append", default=[], metavar="NAME=VALUE",
                   help="set a page setting in index.html that packaging has no key for (e.g. ue-desktop-tiers=0.42=Cinematic)")
    b.add_argument("--link-size", action="append", default=[], metavar="NAME=REGEX",
                   help="a page setting (ue-...) with the stored bytes of the files whose url matches: what a download of them carries")
    b.add_argument("--block-size-for", action="append", default=[], metavar="REGEX=SIZE",
                   help="a smaller (or larger) block size for the files whose path matches (repeatable; e.g. pakchunk1-Wasm.ucas=64KiB)")
    b.add_argument("--notices", type=Path, default=None, metavar="FILE",
                   help="the credits and licences of all the build ships: added to the page's NOTICES.txt, with a link on its cover (with --cover-note)")
    b.add_argument("--cover-note", default=None, metavar="TEXT",
                   help="one line for the cover, the end card and the error card (for example that this is an unofficial port)")
    b.add_argument("--cover-script", default=None, metavar="FILE",
                   help="a script for the cover's progress bar (Web/mwh-cover.js: the bar follows the data worker's start-up bytes), copied beside the page and loaded after the page's loader")
    b.add_argument("--storage-script", default=None, metavar="FILE",
                   help="the storage choice (Web/mwh-storage.js: nothing is stored before the visitor chooses; a check box on the cover), copied beside the page and loaded after the start gate")
    b.add_argument("--gpu-script", default=None, metavar="FILE",
                   help="the WebGPU memory script (Web/mwh-gpu.js: the RHI's one-shot buffers destroyed once submitted), copied beside the page and loaded before its own scripts")
    b.add_argument("--tier-feature", action="append", default=[], metavar="TIER=FEATURE",
                   help="a WebGPU feature the page requires before it picks that tier (wasm-tiers.json; e.g. SM5=float32-blendable)")
    b.add_argument("--groups", default=None, metavar="JSON",
                   help="named byte spans of the game files, {name: [[path, offset, length], ...]} (for example Tools/item_ranges.py's "
                        "folders of an IoStore listing): the list carries them and the worker prefetches a group when the game asks for it")
    b.add_argument("--dev-hooks", action="store_true",
                   help="turn the worker's development test hook on (?mwhdev_block=...: refused downloads for tests); never for visitors")
    b.add_argument("--no-verify", dest="verify", action="store_false", help="skip reading every file back through the layout")
    b.add_argument("--force", action="store_true", help="replace --out when it is an earlier build of this tool")
    b.add_argument("--verbose", action="store_true")
    b.set_defaults(func=build)
    s = sub.add_parser("split", help="a build -> a page folder and a data folder")
    s.add_argument("--from", dest="from_", required=True)
    s.add_argument("--page", required=True)
    s.add_argument("--data", required=True)
    s.add_argument("--data-base-url", default=None)
    s.set_defaults(func=split)
    p = sub.add_parser("pin", help="point a page folder at its data host")
    p.add_argument("--page", required=True)
    p.add_argument("--data-base-url", required=True, help="for example https://raw.githubusercontent.com/<user>/<repo>/<commit sha>/<folder>/")
    p.add_argument("--inject-isolation", action="store_true", help="set index.html's ue-sw-isolation meta to 1 (a page host that cannot send COOP/COEP)")
    p.add_argument("--description", default=None, help="add <meta name=\"description\"> (and a custom-thumbnail marker) to index.html, for a gallery")
    p.set_defaults(func=pin)
    w = sub.add_parser("swap-code", help="put a rebuilt module (and the page's scripts) in the place of the published ones; no assets needed")
    w.add_argument("--page", required=True, help="the published page's folder (index.html, ondemand.json ...)")
    w.add_argument("--binaries", default=None, help="<project>/Binaries/Wasm with the built module")
    w.add_argument("--web", default=None, help="<project>/Web: the page's own scripts and the worker")
    w.add_argument("--out-page", required=True)
    w.add_argument("--out-data", required=True)
    w.set_defaults(func=swap_code)
    r = sub.add_parser("report", help="sum a serve.py --log-json run")
    r.add_argument("--log", required=True)
    r.add_argument("--root", required=True, help="the folder serve.py served")
    r.add_argument("--console", default=None, help="run_page.py's console.log (for the worker's counts and --until)")
    r.add_argument("--until", default=None, help="also sum the bytes served up to the console line containing this text")
    r.add_argument("--json", default=None)
    r.set_defaults(func=report)
    st = sub.add_parser("startup", help="(re)write a published folder's start-up set from recorded runs, in place")
    st.add_argument("--published", required=True)
    st.add_argument("--console", action="append", default=[], metavar="CONSOLE_LOG")
    st.add_argument("--clear", action="store_true", help="remove the start-up set")
    st.add_argument("--verify", default=None, metavar="CONSOLE_LOG",
                    help="a cold visit of this build made after the set was written: fail when the set misses what it read before its first view")
    st.add_argument("--max-uncovered", type=float, default=0.10, help="the share of that visit's blocks the set may miss (default 0.10)")
    st.set_defaults(func=startup)
    args = parser.parse_args(argv)
    if args.func is startup and not args.clear and not args.console and not args.verify:
        parser.error("startup: --console <run_page console.log> (or --clear, or --verify <console.log> alone)")
    args.func(args)


if __name__ == "__main__":
    main()
