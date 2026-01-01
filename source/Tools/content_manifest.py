"""Writes <folder>/MANIFEST.sha256.tsv: one line per file under <folder> (path relative to it, size in bytes, SHA-256), sorted by path,
for a backup of the project's Content folder (Docs/REPRODUCE.md section 6, "Backup"). With --check, compares the folder against the manifest
it holds instead and prints what is missing, extra or different.
Usage: python -I Tools/content_manifest.py <folder> [--check]"""
import hashlib
import os
import sys

NAME = "MANIFEST.sha256.tsv"


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 22), b""):
            h.update(block)
    return h.hexdigest()


def walk(root):
    for d, dirs, files in os.walk(root, followlinks=False):
        dirs[:] = [x for x in dirs if not os.path.islink(os.path.join(d, x))]
        for n in files:
            p = os.path.join(d, n)
            rel = os.path.relpath(p, root).replace("\\", "/")
            if rel != NAME:
                yield rel, p


def main():
    root = sys.argv[1]
    manifest = os.path.join(root, NAME)
    if "--check" in sys.argv:
        want = {}
        with open(manifest, encoding="utf-8") as f:
            for line in f:
                rel, size, digest = line.rstrip("\n").split("\t")
                want[rel] = (int(size), digest)
        have = dict(walk(root))
        bad = 0
        for rel in sorted(set(want) | set(have)):
            if rel not in have:
                print("missing", rel); bad += 1
            elif rel not in want:
                print("extra", rel); bad += 1
            elif os.path.getsize(have[rel]) != want[rel][0] or sha256(have[rel]) != want[rel][1]:
                print("different", rel); bad += 1
        print(f"{len(want)} in the manifest, {bad} not matching")
        sys.exit(1 if bad else 0)
    rows = sorted((rel, os.path.getsize(p), sha256(p)) for rel, p in walk(root))
    with open(manifest, "w", encoding="utf-8", newline="\n") as f:
        for rel, size, digest in rows:
            f.write(f"{rel}\t{size}\t{digest}\n")
    print(f"{len(rows)} files, {sum(r[1] for r in rows) / 2**30:.2f} GiB -> {manifest}")


if __name__ == "__main__":
    main()
