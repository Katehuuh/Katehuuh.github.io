"""The assumptions of MwhRigCheck.cpp (which tables of a rig DNA hold together, and how) on real DNA files.
  python -I rig_check_probe.py <file.dna> ..."""
import struct, sys
import numpy as np

class R:
    def __init__(s, b): s.b, s.p = b, 0
    def u16(s): v = struct.unpack_from(">H", s.b, s.p)[0]; s.p += 2; return v
    def u32(s): v = struct.unpack_from(">I", s.b, s.p)[0]; s.p += 4; return v
    def f32(s): v = struct.unpack_from(">f", s.b, s.p)[0]; s.p += 4; return v
    def arr(s, t):
        n = s.u32(); d = np.dtype(t); v = np.frombuffer(s.b, d, n, s.p); s.p += n * d.itemsize; return v
    def text(s): n = s.u32(); v = s.b[s.p:s.p + n].decode("latin1"); s.p += n; return v
    def texts(s): return [s.text() for _ in range(s.u32())]
    def lods(s): return s.arr(">u2"), [s.arr(">u2") for _ in range(s.u32())]

U, F = ">u2", ">f4"
def table(r): return [r.arr(U), r.arr(U), r.arr(F), r.arr(F), r.arr(F), r.arr(F)]
def below(a, n): return a.size == 0 or int(a.max()) < n

for path in sys.argv[1:]:
    b = open(path, "rb").read()
    r = R(b); r.p = 3
    gen, ver = r.u16(), r.u16()
    at = {}
    if (gen, ver) == (2, 1):
        o = [r.u32() for _ in range(8)]
        at = {"desc": o[0], "defn": o[1], "bhvr": o[2]}
    else:
        for _ in range(r.u32()):
            name = b[r.p:r.p + 4].decode(); r.p += 4; r.u32(); at[name] = r.u32(); r.u32()
    r.p = at["defn"]
    maps = [r.lods() for _ in range(4)]
    gui, raw, joints, shapes, anim, meshes = [r.texts() for _ in range(6)]
    mapping = (r.arr(U), r.arr(U)); parents = r.arr(U)
    r.p = at["bhvr"]
    psd = r.u16(); cond = table(r); prow, pcol, pval = r.arr(U), r.arr(U), r.arr(F)
    rows, cols = r.u16(), r.u16()
    groups = [(r.arr(U), r.arr(U), r.arr(U), r.arr(F), r.arr(U)) for _ in range(r.u32())]
    bs = (r.arr(U), r.arr(U), r.arr(U)); alods = r.arr(U); am = table(r)
    ml, rbfc, solvers, ext, tw, nets = 0, 0, [], [], [], 0
    if "mlbh" in at:
        r.p = at["mlbh"]; ml = len(r.texts())
    if "rbfe" in at:
        r.p = at["rbfe"]; rbfc = len(r.texts()); ext = [(r.arr(U), r.arr(U), r.arr(F)) for _ in range(r.u32())]
    if "rbfb" in at:
        r.p = at["rbfb"]; r.lods()
        for _ in range(r.u32()):
            r.u32(); r.text(); s = (r.arr(U), r.arr(U), r.arr(F)); r.f32(); r.f32(); [r.u16() for _ in range(6)]; solvers.append(s)
        poses = r.u32()
    if "twsw" in at:
        r.p = at["twsw"]
        for _ in range(2):
            tw += [(r.arr(F), r.arr(U), r.arr(U), r.u16()) for _ in range(r.u32())]
    total, nl, nj = len(raw) + psd + ml + rbfc, len(maps[0][0]), len(joints)
    print(f"\n{path[-60:]} v{gen}.{ver} layers={list(at)} joints={nj} rows={rows} lods={nl} raw={len(raw)} psd={psd} ml={ml} rbf={rbfc} cols={cols} channels={len(shapes)} maps={len(anim)} meshes={len(meshes)}")
    ok = lambda n, v: print(f"  {'ok ' if v else 'BAD'} {n}")
    ok("gui", below(cond[0], len(gui)) and below(cond[1], len(raw)) and len({len(c) for c in cond}) == 1)
    ok("psd", len(prow) == len(pcol) == len(pval) and below(pcol, total) and (prow.size == 0 or (prow.min() >= len(raw) and prow.max() < len(raw) + psd)))
    ok("groups values", all(len(v) == len(i) * len(o) for l, i, o, v, j in groups))
    ok("groups inputs", all(below(i, total) for l, i, o, v, j in groups))
    ok("groups outputs", all(below(o, nj * 9) for l, i, o, v, j in groups))
    ok("groups joints", all(below(j, nj) for l, i, o, v, j in groups))
    ok("groups lods", all(o.size == 0 or (len(l) == nl and below(l, len(o) + 1)) for l, i, o, v, j in groups))
    ok("shapes", len(bs[1]) == len(bs[2]) and below(bs[1], total) and below(bs[2], len(shapes)) and (bs[2].size == 0 or (len(bs[0]) == nl and below(bs[0], len(bs[2]) + 1))))
    ok("mapping", below(mapping[0], len(meshes)) and below(mapping[1], len(shapes)))
    ok("maps", len({len(c) for c in am}) == 1 and below(am[0], total) and below(am[1], len(anim)) and (am[1].size == 0 or (len(alods) == nl and below(alods, len(am[1]) + 1))))
    if solvers:
        ok(f"solvers {len(solvers)}", all(below(c, total) and below(p, poses) and len(v) == len(c) * len(p) for c, p, v in solvers))
    if ext:
        ok(f"poses {len(ext)}", all(below(i, total) and below(o, total) and len(o) == len(w) for i, o, w in ext))
    if tw:
        ok(f"twists {len(tw)}", all(below(i, total) and below(o, nj) and len(o) == len(w) for w, o, i, a in tw))
    ok("parents", below(parents, nj))