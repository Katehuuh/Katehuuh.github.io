"""Writes a staged shader archive (ShaderArchive-*.ushaderbytecode) again for a slow link: the same shaders, the ones a start makes in front and
uncompressed, the others behind them as the cook packed them (cycle 8, Docs/CYCLE8_START.md).

The cook compresses every shader by itself with Oodle. That is small on a disk, but the publish's own codec (zstd over 1 to 4 MiB blocks,
Tools/web_publish.py) cannot shrink it any more, although a hundred shaders of one kind hold nearly the same text. Stored uncompressed (an
archive's own way to say so: an entry's Size is its UncompressedSize, FShaderCodeEntry::IsCompressed), the same blocks shrink to a fraction,
and the engine saves the Oodle step of each shader it creates. The shaders' bytes, hashes and maps are the ones of the cook.

  python -I shader_archive.py info <archive>
  python -I shader_archive.py repack <archive> <out> [--first <reads.json>]     (reads.json: {"<file name>": [[first byte, last byte], ...]}, in read order)
  python -I shader_archive.py check <archive> <repacked>                         (every shader of both, decompressed: the same bytes)

Oodle comes with the engine as a static library only: --oodle names a DLL made of it (Tools/oodle_shim, built once with the Visual Studio the engine needs)."""
import argparse
import ctypes
import json
import os
import struct
import sys

VERSION = 3
HAS_LIBRARY_INDEX = 1 << 4      # (FShaderCodeEntry::HasLibraryIndexTag = 1 << SF_NumBits, SF_NumBits 4)
HASH = 8                        # (FShaderHash: 64 bits in 5.9)


class Archive:
    def __init__(self, path, oodle=None):
        self.path = path
        self.data = d = open(path, "rb").read()
        self.oodle = oodle
        at = 0
        (version,) = struct.unpack_from("<I", d, at); at += 4
        if version != VERSION:
            raise SystemExit(f"{path}: version {version}, not {VERSION}")
        def array(size):
            nonlocal at
            (n,) = struct.unpack_from("<i", d, at); at += 4
            if n < 0 or at + n * size > len(d):
                raise SystemExit(f"{path}: not a shader archive as this tool knows it (an array of {n} at {at})")
            raw = d[at:at + n * size]; at += n * size
            return n, raw
        self.map_hashes = array(HASH)
        self.hashes = array(HASH)
        self.maps = array(16)
        n, raw = array(17)
        self.entries = [struct.unpack_from("<QIIB", raw, i * 17) for i in range(n)]
        self.preload = array(16)
        self.indices = array(4)
        self.code_at = at
        if self.hashes[0] != n or self.map_hashes[0] != self.maps[0]:
            raise SystemExit(f"{path}: the counts do not match")
        for off, size, un, tag in self.entries:
            if tag & HAS_LIBRARY_INDEX:
                raise SystemExit(f"{path}: an entry with a library index: not handled")
            if at + off + size > len(d):
                raise SystemExit(f"{path}: an entry past the end")

    def stored(self, i):
        off, size, _, _ = self.entries[i]
        return self.data[self.code_at + off:self.code_at + off + size]

    def shader(self, i):
        off, size, un, _ = self.entries[i]
        code = self.stored(i)
        if size == un:
            return code
        out = ctypes.create_string_buffer(un)
        got = self.oodle.mwh_decompress(code, size, out, un)
        if got != un:
            raise SystemExit(f"{self.path}: shader {i} does not decompress ({got} of {un})")
        return out.raw


def load_oodle(path):
    dll = ctypes.CDLL(os.path.abspath(path))
    dll.mwh_decompress.restype = ctypes.c_longlong
    dll.mwh_decompress.argtypes = [ctypes.c_char_p, ctypes.c_longlong, ctypes.c_char_p, ctypes.c_longlong]
    return dll


def order_of(a, reads):
    """The entries a start read, in its order, then the others as the cook has them."""
    first, seen = [], set()
    starts = sorted(range(len(a.entries)), key=lambda i: a.entries[i][0])
    offs = [a.entries[i][0] + a.code_at for i in starts]
    import bisect
    for lo, hi in reads:
        k = max(0, bisect.bisect_right(offs, lo) - 1)
        while k < len(starts) and offs[k] <= hi:
            i = starts[k]
            if offs[k] + a.entries[i][1] > lo and i not in seen:
                seen.add(i); first.append(i)
            k += 1
    return first, [i for i in starts if i not in seen]


def repack(a, out, first, rest, align=16):
    codes = {}
    entries = [None] * len(a.entries)
    parts, at, own = [], 0, set(first)
    for i in first + rest:
        # (the shaders behind the first ones stay as the cook packed them: the file is read whole into memory after the start, 33 MB instead of 121)
        code = a.shader(i) if i in own else a.stored(i)
        pad = (-at) % align
        if pad:
            parts.append(bytes(pad)); at += pad
        entries[i] = (at, len(code), a.entries[i][2], a.entries[i][3])
        parts.append(code); at += len(code)
    raw = b"".join(struct.pack("<QIIB", *e) for e in entries)
    # the preload entries name (offset, size) pairs of the stored code per map: they are only used where the maps are read whole (none here)
    if a.preload[0]:
        old = {(e[0], e[1]): i for i, e in enumerate(a.entries)}
        pre = []
        for k in range(a.preload[0]):
            o, s = struct.unpack_from("<qq", a.preload[1], k * 16)
            i = old.get((o, s))
            pre.append((entries[i][0], entries[i][1]) if i is not None else None)
        if any(p is None for p in pre):
            pre = []        # (merged ranges: rebuilt below)
        preload = pre
    else:
        preload = []
    if a.preload[0] and not preload:
        # one range for every shader of a map, in the map's order; the maps' own counts follow
        maps, preload = [], []
        idx = struct.unpack("<%dI" % a.indices[0], a.indices[1])
        for m in range(a.maps[0]):
            io, ns, _, _ = struct.unpack_from("<IIII", a.maps[1], m * 16)
            p0 = len(preload)
            preload += [(entries[idx[io + k]][0], entries[idx[io + k]][1]) for k in range(ns)]
            maps.append(struct.pack("<IIII", io, ns, p0, ns))
        maps_raw = b"".join(maps)
    else:
        maps_raw = a.maps[1]
    head = struct.pack("<I", VERSION)
    head += struct.pack("<i", a.map_hashes[0]) + a.map_hashes[1] + struct.pack("<i", a.hashes[0]) + a.hashes[1]
    head += struct.pack("<i", a.maps[0]) + maps_raw + struct.pack("<i", len(entries)) + raw
    head += struct.pack("<i", len(preload)) + b"".join(struct.pack("<qq", *p) for p in preload) + struct.pack("<i", a.indices[0]) + a.indices[1]
    with open(out, "wb") as f:
        f.write(head)
        for p in parts:
            f.write(p)
    return len(head), at


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("what", choices=["info", "repack", "check"])
    ap.add_argument("archive"); ap.add_argument("out", nargs="?")
    ap.add_argument("--first"); ap.add_argument("--oodle", default=os.environ.get("MWH_OODLE_DLL", ""))
    o = ap.parse_args()
    oodle = load_oodle(o.oodle) if o.oodle else None
    a = Archive(o.archive, oodle)
    stored = sum(e[1] for e in a.entries); raw = sum(e[2] for e in a.entries)
    print(f"{os.path.basename(o.archive)}: {len(a.entries)} shaders in {a.maps[0]} maps, header {a.code_at}, stored {stored / 1048576:.1f} MiB, uncompressed {raw / 1048576:.1f} MiB, preload entries {a.preload[0]}")
    if o.what == "info":
        by = {}
        for _, s, u, t in a.entries:
            x = by.setdefault(t & 15, [0, 0, 0]); x[0] += 1; x[1] += s; x[2] += u
        for t, x in sorted(by.items()):
            print(f"  frequency {t}: {x[0]} shaders, {x[1] / 1048576:.1f} MiB stored, {x[2] / 1048576:.1f} raw")
    elif o.what == "repack":
        reads = json.load(open(o.first, encoding="utf-8")).get(os.path.basename(o.archive), []) if o.first else []
        first, rest = order_of(a, reads)
        head, code = repack(a, o.out, first, rest)
        n = sum(a.entries[i][2] for i in first)
        print(f"  {len(first)} shaders a start reads come first ({n / 1048576:.1f} MiB raw), {len(rest)} after them; {(head + code) / 1048576:.1f} MiB written")
    else:
        b = Archive(o.out, oodle)
        if a.hashes != b.hashes or a.map_hashes != b.map_hashes or a.indices != b.indices or [e[3] for e in a.entries] != [e[3] for e in b.entries]:
            sys.exit("check: the tables differ")
        bad = [i for i in range(len(a.entries)) if a.shader(i) != b.shader(i)]
        print(f"check: {len(a.entries)} shaders, {len(bad)} differ")
        sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
