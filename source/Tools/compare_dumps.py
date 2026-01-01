"""Compares two vertex dumps written by `mwh.dump` (raw little-endian float32 x,y,z per evaluated DNA vertex).

Prints the count, the largest absolute difference, how many coordinates differ by more than the tolerance, and the
spike-style checksum (sum of x + 2y + 3z) of each. Exit code 0 when every coordinate is within the tolerance.
With --bytes the files are compared as raw records of that many bytes (skin weight dumps, mwh.outfitdump's _weights.bin:
60 bytes per vertex), which must match exactly.
Usage: python compare_dumps.py <a.bin> <b.bin> [--tol 1e-4] [--bytes 60] [--json <out.json>]
"""
import argparse
import array
import json
import sys


def load(path):
    data = array.array("f")
    with open(path, "rb") as f:
        data.frombytes(f.read())
    if sys.byteorder != "little":
        data.byteswap()
    return data


def checksum(values):
    return sum(values[i] + 2.0 * values[i + 1] + 3.0 * values[i + 2] for i in range(0, len(values) - 2, 3))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("a")
    parser.add_argument("b")
    parser.add_argument("--tol", type=float, default=1e-4)
    parser.add_argument("--json", default="")
    parser.add_argument("--bytes", type=int, default=0)
    args = parser.parse_args()
    if args.bytes:
        ra, rb = open(args.a, "rb").read(), open(args.b, "rb").read()
        n = args.bytes
        report = {"a": args.a, "b": args.b, "bytes_a": len(ra), "bytes_b": len(rb), "record_bytes": n}
        if len(ra) != len(rb):
            report["error"] = "different lengths"
        else:
            differ = [i for i in range(0, len(ra), n) if ra[i:i + n] != rb[i:i + n]]
            report.update(records=len(ra) // n, records_differing=len(differ), first_differing=differ[0] // n if differ else -1,
                          bit_identical=ra == rb)
        print(json.dumps(report, indent=1))
        if args.json:
            with open(args.json, "w", encoding="utf-8") as f:
                json.dump(report, f, indent=1)
        return 0 if report.get("bit_identical") else 1
    a, b = load(args.a), load(args.b)
    report = {"a": args.a, "b": args.b, "floats_a": len(a), "floats_b": len(b), "tolerance": args.tol}
    if len(a) != len(b):
        report["error"] = "different lengths"
        print(json.dumps(report, indent=1))
        return 2
    diffs = [abs(x - y) for x, y in zip(a, b)]
    worst = max(range(len(diffs)), key=diffs.__getitem__) if diffs else 0
    report.update(
        vertices=len(a) // 3,
        max_abs_diff=max(diffs) if diffs else 0.0,
        worst_vertex=worst // 3,
        mean_abs_diff=sum(diffs) / len(diffs) if diffs else 0.0,
        over_tolerance=sum(1 for d in diffs if d > args.tol),
        bit_identical=a.tobytes() == b.tobytes(),
        checksum_a=checksum(a),
        checksum_b=checksum(b),
    )
    print(json.dumps(report, indent=1))
    if args.json:
        with open(args.json, "w", encoding="utf-8") as f:
            json.dump(report, f, indent=1)
    return 0 if report["over_tolerance"] == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
