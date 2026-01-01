"""Makes a published folder (Tools/web_publish.py) start with fewer bytes and fewer requests (cycle 8, Docs/CYCLE8_START.md), from the
record of a cold visit of it: every range the start read ('SW OD READS', Web/sw_ondemand.js; or the 'SW OD READ' lines of a traced visit).

  1. with --shaders-on-demand the shader archives are written again (Tools/shader_archive.py): the shaders of the pipelines a start makes come first,
     uncompressed (zstd shrinks a block of like shaders far better than the cook's Oodle does each one alone). The folder's own PipelinePrewarm list
     names them, about 300 of 7,500. The engine reads an archive in pieces of 1 MiB, so in the cook's order those 300 touched every piece of its 38 MB;
  2. the start packs: a start reads small parts of many large files (the last bytes of 50 containers, a texture here and there), each in a 1 MiB
     block of its own. Those parts go into files of their own, one after another in the order they are read, and the list says where each one is
     ("packed", Web/DELIVERY.md 5). The containers stay as they are: whatever the packs do not hold comes from their own blocks;
  3. the start-up set names the blocks of the packs, the shaders and the files read whole, in the order of the reads.

  python -I start_pack.py --published <folder> --console <console.log> [--oodle <dll>] [--until <regex>]
      --oodle    Tools/oodle_shim's DLL; without it (and without MWH_OODLE_DLL) the shader archives stay as they are
      --until    only the reads before the first console line that matches (a traced visit that went on)
Works in place: what it changes is written beside and moved over the old file, so a folder of hard links does not change its source."""
import argparse
import hashlib
import json
import os
import re
import struct
import sys
import tempfile
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import shader_archive  # noqa: E402
import web_publish as wp  # noqa: E402

GAP = 4096              # two reads of a file this close are one span
WHOLE = 0.6             # a file the start reads this much of keeps its own blocks
RAW_PACK, ZSTD_PACK = "MetaWebHuman/Start/start-raw.pack", "MetaWebHuman/Start/start-zstd.pack"
WHOLE_CONTAINER = 0.95  # ... and of a container, whose blocks hold packages of all kinds
PACK_MAX = 88 << 20     # a pack larger than this goes on in the next one (a data file is at most 95 MiB)
SHADER_BS = 1 << 20     # (the engine's own read size: a shader the start's part does not hold costs one such block)
ARCHIVE = re.compile(r"/ShaderArchive-[^/]*\.ushaderbytecode$")


def is_zstd(pack: str) -> bool:
    return pack.startswith(ZSTD_PACK[:-len(".pack")])


def reads_of(console: str, until: str | None) -> tuple[list, list]:
    """([(path, first, last), ...] in read order, the ones before the first picture: the start's character (mwh.Start.Early), else the engine being ready)"""
    lines = Path(console).read_text(encoding="utf-8", errors="replace").splitlines()
    traced, ready = [], None
    first_picture = r"UE_RUN MWH_EARLY_READY" if any("UE_RUN MWH_EARLY_READY" in x for x in lines) else r"UE_RUN READY$"
    for line in lines:
        if until and re.search(until, line):
            break
        if re.search(first_picture, line) and ready is None:
            ready = len(traced)
        m = re.search(r"SW OD READ (\S+) (\d+) (\d+)$", line)
        if m:
            traced.append((m[1], int(m[2]), int(m[3])))
    if traced:
        return traced, traced[:ready]
    records = [json.loads(x.split("SW OD READS ", 1)[1]) for x in lines if "SW OD READS {" in x]
    if not records:
        wp.die(f"{console} has no 'SW OD READS' record and no traced reads")
    out = [[(r["paths"][i], a, b) for i, a, b in r["reads"]] for r in records]
    # (the last record says how many of its reads the first picture took; without the start's character: what the engine had read as it was ready)
    picture = records[-1].get("picture")
    return out[-1], out[-1][:picture] if picture else out[0]


class Folder:
    def __init__(self, root: Path):
        self.root = root
        self.manifest = json.loads((root / "ondemand.json").read_text(encoding="utf-8"))
        self.files, self.data = self.manifest["files"], self.manifest["data"]
        self.node = wp.find_node()
        if not self.node:
            wp.die("start_pack needs node with zstd (22.15 or later)")
        self.zdec = wp.ZstdDecoder(self.node)

    def read(self, url: str) -> bytes:
        return b"".join(wp.read_file_through_layout(self.root, self.manifest, url, self.zdec))

    def put(self, url: str, own: Path, bs: int, codec: bool, threads: int) -> None:
        """A game file (own: its bytes) as one data file and its entry; an entry of that name is replaced"""
        size = own.stat().st_size
        crcs, h = [], hashlib.sha1()
        with open(own, "rb") as f:
            while b := f.read(bs):
                h.update(b); crcs.append(zlib.crc32(b) & 0xFFFFFFFF)
        entry = {"size": size, "sha1": h.hexdigest(), "bs": bs, "crc": "".join(f"{c:08x}" for c in crcs)}
        dest = self.root / (url + (".odz" if codec else ""))
        dest.parent.mkdir(parents=True, exist_ok=True)
        new = dest.with_name(dest.name + ".new")
        if codec:
            entry["c"] = wp.zstd_compress_file(self.node, own, new, bs, 19, 0, threads)
            entry["z"] = "zstd"
        else:
            new.write_bytes(own.read_bytes())
        os.replace(new, dest)
        rel = wp.rel_posix(dest, self.root)
        item = {"url": rel, "size": dest.stat().st_size, "sha1": hashlib.sha1(dest.read_bytes()).hexdigest()}
        if item["size"] > 95 << 20:
            wp.die(f"{rel}: {item['size']} bytes, too large for one data file")
        at = next((i for i, d in enumerate(self.data) if d["url"] == rel), None)
        if at is None:
            self.data.append(item); at = len(self.data) - 1
        else:
            self.data[at] = item
        entry["segs"] = [[at, 0, item["size"]]]
        self.files[url] = entry

    def relist(self, url: str, old: dict) -> None:
        """The page's own lists (wasm-manifest.json, wasm-cache.json) name the game's files with size and sha1"""
        new = self.files[url]
        for name in ("wasm-manifest.json", "wasm-cache.json"):
            p = self.root / name
            t = p.read_text(encoding="utf-8")
            a, b = f'"size": {old["size"]}, "sha1": "{old["sha1"]}"', f'"size": {new["size"]}, "sha1": "{new["sha1"]}"'
            if t.count(a) != 1:
                wp.die(f"{name}: {url} is not listed as expected ({t.count(a)} times)")
            q = p.with_name(name + ".new")
            q.write_text(t.replace(a, b), encoding="utf-8", newline="")
            os.replace(q, p)


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--published", required=True); ap.add_argument("--console", required=True)
    ap.add_argument("--oodle", default=os.environ.get("MWH_OODLE_DLL", "")); ap.add_argument("--until")
    ap.add_argument("--threads", type=int, default=4)
    ap.add_argument("--shaders-on-demand", action="store_true", help="the build reads a shader when it is made (r.ShaderCodeLibrary.PreloadShaderMaps=0): the shader archives are written again")
    o = ap.parse_args()
    f = Folder(Path(o.published).resolve())
    if f.manifest.get("packed"):
        wp.die("this folder has start packs already: publish again, or record on the folder without them")
    reads, early = reads_of(o.console, o.until)
    reads = [(p, a, b) for p, a, b in reads if p in f.files and f.files[p]["size"] > 0]
    n_ready = len([1 for p, _, _ in early if p in f.files and f.files[p]["size"] > 0])
    before = wp.stored_bytes(f.files, wp.listed_blocks(f.manifest.get("startup", [])))
    f.manifest.pop("startup", None)
    old_reads = {}
    for p, a, b in reads:
        old_reads.setdefault(p, []).append((a, b))

    # 1. the shader archives
    moved = {}      # archive -> (the old archive, the new one, both parsed): where a read of the old file lies in the new one
    with tempfile.TemporaryDirectory(dir=f.root, prefix=".startpack-") as tmp:
        tmp = Path(tmp)
        wanted = set()
        for url in [u for u in f.files if re.search(r"/PipelinePrewarm-[^/]*\.jsonl$", "/" + u)]:
            wanted |= {int(x, 16) for x in re.findall(r'"([0-9A-F]{16})"', f.read(url).decode("utf-8"))}
        archives = [u for u in f.files if ARCHIVE.search("/" + u)]
        if archives and not o.shaders_on_demand:
            # (r.ShaderCodeLibrary.PreloadShaderMaps 1, the engine's default: every shader is read at the start and kept in memory. Stored uncompressed they would be 108 MB of
            # the wasm heap instead of 32, and nothing of them could wait. The reads do not tell the two apart: single shaders lie all over the cook's archives)
            print("  shader archives: left as they are (without --shaders-on-demand this build reads them whole at its start)")
            archives = []
        for url in archives if o.oodle else []:
            a_path, b_path = tmp / "a.bin", tmp / "b.bin"
            a_path.write_bytes(f.read(url))
            oodle = shader_archive.load_oodle(o.oodle)
            a = shader_archive.Archive(str(a_path), oodle)
            hashes = struct.unpack(">%dQ" % a.hashes[0], a.hashes[1])      # (the list writes a hash as its bytes lie)
            by_place = sorted(range(len(a.entries)), key=lambda i: a.entries[i][0])
            first = [i for i in by_place if hashes[i] in wanted] if old_reads.get(url) else []
            mine = set(first)
            rest = [i for i in by_place if i not in mine]
            shader_archive.repack(a, str(b_path), first, rest)
            b = shader_archive.Archive(str(b_path), oodle)
            if a.hashes != b.hashes or a.map_hashes != b.map_hashes or any(a.shader(i) != b.shader(i) for i in range(len(a.entries))):
                wp.die(f"{url}: the archive written again does not hold the same shaders")
            old, old_c = dict(f.files[url]), sum(f.files[url].get("c") or [f.files[url]["size"]])
            old_url = f.data[old["segs"][0][0]]["url"]
            f.put(url, b_path, SHADER_BS, True, o.threads)
            if old_url != url + ".odz":
                wp.die(f"{url}: its data file {old_url} is not replaced by {url}.odz")
            f.relist(url, old)
            hot = b.code_at + max([b.entries[i][0] + b.entries[i][1] for i in first], default=0)
            moved[url] = hot
            print(f"  {url.rsplit('/', 1)[-1]}: {len(first)} of {len(a.entries)} shaders are the start's, in the first {wp.mib(hot)} of {wp.mib(f.files[url]['size'])}; "
                  f"stored {wp.mib(old_c)} -> {wp.mib(sum(f.files[url]['c']))}, the start's part {wp.mib(sum(f.files[url]['c'][:-(-hot // SHADER_BS)]))}")

        # 2. the packs
        def union(spans):
            out = []
            for a, b in sorted(spans):
                if out and a <= out[-1][1] + 1 + GAP:
                    out[-1][1] = max(out[-1][1], b)
                else:
                    out.append([a, b])
            return out
        packed, blobs, kept, length = {}, {}, set(), {}
        def pack_with_room(first, size):
            n, name = 1, first
            while name in length and length[name] + size > PACK_MAX:
                n += 1; name = first.replace(".pack", f"-{n}.pack")
            length.setdefault(name, 0); blobs.setdefault(name, [])
            return name
        # (what the first picture reads is one set of spans, what comes after it another: a later read beside an earlier one does not go before the picture)
        by_file = [{}, {}]
        for n, (p, a, b) in enumerate(reads):
            by_file[n >= n_ready].setdefault(p, []).append((a, b))
        spans_of = {p: [union(r), []] for p, r in by_file[0].items()}
        for p, r in by_file[1].items():
            have = spans_of.setdefault(p, [[], []])
            for a, b in union(r):
                for lo, hi in have[0]:
                    if hi < a or lo > b:
                        continue
                    if lo > a:
                        have[1].append([a, lo - 1])
                    a = hi + 1
                if a <= b:
                    have[1].append([a, b])
        for p, (one, two) in spans_of.items():
            # (a file of one kind, read to the most part, in its own blocks; a container only when next to nothing of it can wait)
            whole = WHOLE if f.files[p].get("z") else WHOLE_CONTAINER
            if p in moved or (f.files[p]["size"] > 2 << 20 and sum(b - a + 1 for a, b in one + two) >= whole * f.files[p]["size"]):
                kept.add(p)
        def cut_out(p, spans):
            """{first byte: the bytes} of some spans of a file, which is read through once (a container of the start has up to 1.4 GB: never whole in memory)"""
            out, at, last = {lo: bytearray() for lo, _ in spans}, 0, max(hi for _, hi in spans)
            for block in wp.read_file_through_layout(f.root, f.manifest, p, f.zdec):
                for lo, hi in spans:
                    if lo < at + len(block) and hi >= at:
                        out[lo] += block[max(lo - at, 0):hi + 1 - at]
                at += len(block)
                if at > last:
                    break
            return out
        # (every span whole where it is first read; its bytes are taken file by file)
        order, done = [], set()
        for n, (p, a, b) in enumerate(reads):
            if p in kept:
                continue
            for k, (lo, hi) in enumerate(spans_of[p][n >= n_ready]):
                if lo <= b and hi >= a and (p, lo) not in done:
                    done.add((p, lo)); order.append((p, lo, hi))
        content = {}
        for p in dict.fromkeys(x[0] for x in order):
            for lo, data in cut_out(p, [(lo, hi) for q, lo, hi in order if q == p]).items():
                content[(p, lo)] = bytes(data)
        for p, lo, hi in order:
            pack = pack_with_room(ZSTD_PACK if f.files[p].get("z") else RAW_PACK, hi - lo + 1)
            packed.setdefault(p, []).append([lo, hi - lo + 1, pack, length[pack]])
            blobs[pack].append(content[(p, lo)]); length[pack] += hi - lo + 1
        for pack, parts in blobs.items():
            if parts:
                q = tmp / "pack.bin"
                q.write_bytes(b"".join(parts))
                f.put(pack, q, 1 << 20, is_zstd(pack), o.threads)
        for p in packed:
            packed[p].sort()

    # 3. the start-up set, in the order of the reads
    startup, seen = [], set()
    ready_blocks = None
    def need(p, a, b):
        bs = f.files[p]["bs"]
        for i in range(a // bs, b // bs + 1):
            if (p, i) in seen:
                continue
            seen.add((p, i))
            if startup and startup[-1][0] == p and startup[-1][2] == i - 1:
                startup[-1][2] = i
            else:
                startup.append([p, i, i])
    for n, (p, lo, hi) in enumerate(reads):
        if n == n_ready:
            ready_blocks = set(seen)
        if p in moved:
            need(p, 0, moved[p] - 1)
        elif p in kept:
            need(p, lo, hi)
        else:
            for off, size, pack, at in packed[p]:
                x, y = max(lo, off), min(hi, off + size - 1)
                if x <= y:
                    need(pack, at + x - off, at + y - off)
    start_total = wp.stored_bytes(f.files, seen)
    # behind everything the start needs: the rest of the shader archives (a shader read later comes from memory then, not over the network in the middle of a frame)
    for url in moved:
        need(url, 0, f.files[url]["size"] - 1)
    f.manifest["packed"], f.manifest["startup"] = packed, startup
    total = wp.stored_bytes(f.files, seen)
    f.manifest["startup_ready"] = round(wp.stored_bytes(f.files, ready_blocks) / total, 3) if ready_blocks else f.manifest.get("startup_ready", 0.5)
    if ready_blocks:
        print(f"  until the first picture: {wp.mib(wp.stored_bytes(f.files, ready_blocks))}")
    f.manifest["id"] = hashlib.sha1("\n".join(f"{u} {x['sha1']} {x['size']}" for u, x in sorted(f.files.items())).encode()).hexdigest()
    # (every span reads back from its pack)
    for pack in blobs:
        if blobs[pack] and f.read(pack) != b"".join(blobs[pack]):
            wp.die(f"{pack} does not read back")
    q = f.root / "ondemand.json.new"
    q.write_text(json.dumps(f.manifest, separators=(",", ":")), encoding="utf-8")
    os.replace(q, f.root / "ondemand.json")
    f.zdec.close()
    print(f"  start packs: {len(length)}, {sum(map(len, packed.values()))} spans of {len(packed)} files, {wp.mib(sum(n for k, n in length.items() if not is_zstd(k)))} of containers, "
          f"{wp.mib(sum(n for k, n in length.items() if is_zstd(k)))} of other files (stored {wp.mib(sum(sum(f.files[k]['c']) for k in length if is_zstd(k)))}); {len(kept)} files keep their own blocks")
    print(f"  the start itself: {wp.mib(start_total)}; behind it the rest of the shader archives")
    print(f"start_pack: the start-up set was {wp.mib(before)}, is {wp.mib(total)} in {len(seen)} blocks ({f.manifest['startup_ready']:.0%} until the first picture)")


if __name__ == "__main__":
    main()
