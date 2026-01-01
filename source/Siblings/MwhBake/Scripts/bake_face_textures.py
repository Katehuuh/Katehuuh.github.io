# Bakes the raw cloud face texture sources per high-frequency (HF) index.
#
# Output: <out>\hf_<NNN>\<Map>_<R>k.png  for Map in Basecolor, CM1-3, Normal, WM1-3, Cavity
#         <out>\manifest.json            one entry per file (index, map, resolution, bytes, sha256, request seconds ...)
#
# The PNG bytes are written exactly as returned by Epic's FFaceTextureSynthesisServiceRequest (C++ helper
# unreal.MwhBakeLibrary.download_face_texture_raw). That request carries only (HF index, map, resolution), no skin tone:
#   GET <TextureSynthesisServiceUrl>/v1/versions/5.9/areas/face/textureTypes/{albedo|normal|cavity}
#       /highFrequencyIds/<hf>/animatedMaps/<0-3>/resolutions/<2|4|8>k
# so the albedo maps are the tone-independent HF albedo that the editor later combines with the tone locally.
#
# Arguments (MWH_ARGS):
#   --hf 0-152 | 0,1,5      HF indices (default 0-152)
#   --res 2048              2048 | 4096 | 8192
#   --maps all | Basecolor,Normal,...
#   --pause-min 5 --pause-max 10   pause after every request that reached the cloud
#   --out <dir>             default <MWH_CLOUD>\face
#   --max-retries 4         per map, exponential back-off 30 s, 60 s, 120 s, 240 s
#   --max-consecutive-failures 6   stop the run after this many failed maps in a row
import argparse
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)) if "__file__" in globals() else os.path.join(os.environ.get("MWH_PROJECT_DIR", "."), "Scripts"))
import mwh_common as C  # noqa: E402

import json  # noqa: E402
import unreal  # noqa: E402


def parse_indices(spec):
    out = []
    for part in spec.split(","):
        part = part.strip()
        if not part:
            continue
        if "-" in part:
            a, b = part.split("-")
            out.extend(range(int(a), int(b) + 1))
        else:
            out.append(int(part))
    return sorted(set(out))


def verify_png(path, res):
    hdr = C.png_header(path)
    if not hdr or not C.png_complete(path):
        return None
    if hdr["width"] != res or hdr["height"] != res:
        return None
    return hdr


def main(progress):
    ap = argparse.ArgumentParser()
    ap.add_argument("--hf", default="0-152")
    ap.add_argument("--res", type=int, default=2048)
    ap.add_argument("--maps", default="all")
    ap.add_argument("--pause-min", type=float, default=5.0)
    ap.add_argument("--pause-max", type=float, default=10.0)
    ap.add_argument("--out", default=os.path.join(C.CLOUD_ROOT, "face"))
    ap.add_argument("--max-retries", type=int, default=4)
    ap.add_argument("--max-consecutive-failures", type=int, default=6)
    ap.add_argument("--timeout", type=float, default=900.0)
    a = ap.parse_args(C.script_args())

    hfs = parse_indices(a.hf)
    maps = C.FACE_MAPS if a.maps == "all" else [m.strip() for m in a.maps.split(",")]
    rk = f"{a.res >> 10}k"
    os.makedirs(a.out, exist_ok=True)
    manifest_path = os.path.join(a.out, "manifest.json")
    manifest = C.load_json(manifest_path, {"entries": {}})
    entries = manifest.setdefault("entries", {})
    manifest["format"] = ("raw PNG bytes as returned by FFaceTextureSynthesisServiceRequest; key = hf/map/resolution; "
                          "albedo maps (Basecolor, CM1-3) are tone-independent HF albedo")
    progress("plan", hf=hfs, maps=maps, res=a.res, out=a.out)

    if not C.cloud_login_ok(progress):
        progress("STOP_LOGIN_REQUIRED", note="persistent Epic login not valid; sign in once in the editor UI, then relaunch")
        C.save_json(os.path.join(a.out, "STOPPED_LOGIN_REQUIRED.json"), {"t": time.time()})
        return

    consecutive_failures = 0
    totals = {"downloaded": 0, "skipped": 0, "failed": 0, "cloud_requests": 0, "bytes": 0}
    for hf in hfs:
        d = os.path.join(a.out, f"hf_{hf:03d}")
        os.makedirs(d, exist_ok=True)
        for m in maps:
            ttype = C.FACE_MAPS.index(m)
            path = os.path.join(d, f"{m}_{rk}.png")
            key = f"{hf}/{m}/{a.res}"

            # resumable: keep a file that verifies and matches its manifest entry
            if os.path.exists(path):
                hdr = verify_png(path, a.res)
                e = entries.get(key)
                size = os.path.getsize(path)
                if hdr and e and e.get("bytes") == size and e.get("sha256") == C.sha256_file(path):
                    totals["skipped"] += 1
                    continue
                if hdr and not e:  # file from an interrupted run, entry lost: re-register it
                    entries[key] = {"index": hf, "map": m, "map_type": ttype, "resolution": a.res, "bytes": size,
                                    "sha256": C.sha256_file(path), "request_seconds": None, "recovered": True,
                                    "file": os.path.relpath(path, a.out), **hdr}
                    C.save_json(manifest_path, manifest)
                    totals["skipped"] += 1
                    continue
                os.remove(path)

            ok = False
            for attempt in range(a.max_retries + 1):
                r = json.loads(unreal.MwhBakeLibrary.download_face_texture_raw(hf, ttype, a.res, path, a.timeout))
                if r.get("went_to_cloud"):
                    totals["cloud_requests"] += 1
                if r.get("ok"):
                    hdr = verify_png(path, a.res)
                    if hdr:
                        size = os.path.getsize(path)
                        entries[key] = {"index": hf, "map": m, "map_type": ttype, "resolution": a.res, "bytes": size,
                                        "sha256": C.sha256_file(path), "request_seconds": round(r["seconds"], 3),
                                        "went_to_cloud": r.get("went_to_cloud"), "attempt": attempt,
                                        "utc": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
                                        "file": os.path.relpath(path, a.out), **hdr}
                        C.save_json(manifest_path, manifest)
                        progress("map_ok", hf=hf, map=m, bytes=size, seconds=round(r["seconds"], 2),
                                 cloud=r.get("went_to_cloud"), **hdr)
                        totals["downloaded"] += 1
                        totals["bytes"] += size
                        ok = True
                    else:
                        progress("map_bad_png", hf=hf, map=m, result=r, header=C.png_header(path))
                        if os.path.exists(path):
                            os.rename(path, path + f".bad{attempt}")
                else:
                    progress("map_fail", hf=hf, map=m, attempt=attempt, result=r)
                    if r.get("error") in C.FATAL_ERRORS:
                        progress("STOP_FATAL", error=r.get("error"), note="login/EULA/argument problem; not retrying")
                        C.save_json(manifest_path, manifest)
                        return
                if ok:
                    break
                back = 30 * (2 ** attempt)
                progress("backoff", seconds=back)
                time.sleep(back)

            if r.get("went_to_cloud"):
                C.throttle(a.pause_min, a.pause_max)
            if ok:
                consecutive_failures = 0
            else:
                totals["failed"] += 1
                consecutive_failures += 1
                if consecutive_failures >= a.max_consecutive_failures:
                    progress("STOP_TOO_MANY_FAILURES", consecutive=consecutive_failures)
                    C.save_json(manifest_path, manifest)
                    return
        progress("hf_done", hf=hf, totals=totals)

    manifest["updated"] = time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime())
    C.save_json(manifest_path, manifest)
    progress("summary", totals=totals, manifest_entries=len(entries))


C.run_main(os.environ.get("MWH_RUN_NAME", "face"), main)
