"""A material's or a material function's graph out of an uncooked .uasset (UE 5.9), as text, without the editor: only to learn which operations make a
colour. python Tools/uasset_graph.py <file.uasset> [word ...] (only the lines with one of the words)"""
import struct
import sys


class A:
    def __init__(s, b): s.b, s.p = b, 0
    def u8(s): s.p += 1; return s.b[s.p - 1]
    def i32(s): v = struct.unpack_from("<i", s.b, s.p)[0]; s.p += 4; return v
    def u32(s): v = struct.unpack_from("<I", s.b, s.p)[0]; s.p += 4; return v
    def i64(s): v = struct.unpack_from("<q", s.b, s.p)[0]; s.p += 8; return v
    def f32(s): v = struct.unpack_from("<f", s.b, s.p)[0]; s.p += 4; return v
    def str(s):
        n = s.i32()
        if n == 0: return ""
        if n < 0: v = s.b[s.p:s.p - 2 * n - 2].decode("utf-16-le"); s.p += -2 * n; return v
        v = s.b[s.p:s.p + n - 1].decode("latin1"); s.p += n; return v


class Asset:
    def __init__(s, path):
        a = s.a = A(open(path, "rb").read()); assert a.u32() == 0x9E2A83C1
        legacy = a.i32()
        if legacy != -4: a.i32()
        ue4 = a.i32(); s.v5 = v5 = a.i32() if legacy <= -8 else 0; a.i32()
        if v5 >= 1016: a.p += 20; a.i32()
        for _ in range(a.i32()): a.p += 20
        if v5 < 1016: a.i32()
        s.package = a.str(); a.u32(); n_names, o_names = a.i32(), a.i32()
        if v5 >= 1008: a.i32(); a.i32()
        a.str(); a.i32(); a.i32(); n_exp, o_exp, n_imp, o_imp = a.i32(), a.i32(), a.i32(), a.i32()
        a.p = o_names; s.names = []
        for _ in range(n_names): s.names.append(a.str()); a.p += 4
        a.p = o_imp; s.imports = []
        for _ in range(n_imp):
            s.name(); cls = s.name(); outer = a.i32(); nm = s.name(); s.name()
            if v5 >= 1003: a.i32()
            s.imports.append((cls, outer, nm))
        a.p = o_exp; s.exports = []
        for _ in range(n_exp):
            c, _su, _t, o = a.i32(), a.i32(), a.i32(), a.i32(); nm = s.name(); a.u32(); size, off = a.i64(), a.i64(); a.p += 12
            if v5 < 1005: a.p += 16
            if v5 >= 1006: a.p += 4
            a.p += 4 + 4 + 4
            if v5 >= 1003: a.p += 4
            a.p += 20; st = en = 0
            if v5 >= 1010: st, en = a.i64(), a.i64()
            s.exports.append({"cls": c, "outer": o, "name": nm, "size": size, "off": off, "st": st, "en": en})
        for e in s.exports: e["cls"] = s.ref(e["cls"])
        s.cache = {}

    def name(s):
        i, n = s.a.i32(), s.a.i32(); return s.names[i] + ("_%d" % (n - 1) if n else "")

    def ref(s, i):
        if i == 0: return None
        if i < 0: return s.imports[-i - 1][2]
        return s.exports[i - 1]["name"]

    def path(s, i):
        """an imported object with its package"""
        out = []
        while i < 0: c, o, n = s.imports[-i - 1]; out.append(n); i = o
        return ".".join(reversed(out))

    def props(s, i):
        """an export's properties by name (a list where there is more than one)"""
        if i in s.cache: return s.cache[i]
        e = s.exports[i]; a = s.a; a.p = e["off"] + e["st"]; end = e["off"] + (e["en"] or e["size"])
        if s.v5 >= 1011: a.u8()
        out = s.cache[i] = {}
        s.tags(end, out)
        return out

    def tags(s, end, out):
        a = s.a
        while a.p < end:
            n = s.name()
            if n == "None": break
            if s.v5 < 1012:  # the older tag: one type, then what it needs
                t = s.name(); types = [t]; size = a.i32(); idx = a.i32(); fl = 0
                if t == "StructProperty": types.append(s.name()); a.p += 16
                elif t == "BoolProperty": fl = 16 if a.u8() else 0
                elif t in ("ByteProperty", "EnumProperty", "ArrayProperty", "SetProperty"): types.append(s.name())
                elif t == "MapProperty": types += [s.name(), s.name()]
                if a.u8(): a.p += 16
                if s.v5 >= 1011:
                    x = a.u8()
                    if x & 2: a.p += 5
                if len(types) > 1 and types[1] in ("LinearColor", "Guid", "ExpressionInput", "Vector2D", "Vector4", "IntPoint"): fl |= 8
                at = a.p; v = s.value(types, size, fl, at + size); a.p = at + size
                if n in out: out.setdefault(n + "[]", [out[n]]).append(v)
                else: out[n] = v
                continue
            types, left = [], 1
            while left > 0: t = s.name(); c = a.i32(); types.append(t); left += c - 1
            size = a.i32(); fl = a.u8()
            idx = a.i32() if fl & 1 else 0
            if fl & 2: a.p += 16
            if fl & 4:
                x = a.u8()
                if x & 2: a.p += 5
            at = a.p; v = s.value(types, size, fl, at + size); a.p = at + size
            if idx or n in out: out.setdefault(n + "[]", [out[n]] if n in out else []).append(v)
            if n not in out: out[n] = v

    def value(s, types, size, fl, end):
        a = s.a; t = types[0]
        try:
            if t == "BoolProperty": return bool(fl & 16)
            if t in ("FloatProperty",): return round(a.f32(), 6)
            if t == "DoubleProperty": return struct.unpack_from("<d", a.b, a.p)[0]
            if t in ("IntProperty",): return a.i32()
            if t in ("NameProperty", "EnumProperty"): return s.name()
            if t == "ByteProperty": return s.name() if size == 8 else a.u8()
            if t == "StrProperty": return a.str()
            if t == "ObjectProperty": return ("obj", a.i32())
            if t == "StructProperty":
                st = types[1]
                if st in ("ExpressionInput", "MaterialAttributesInput", "ColorMaterialInput", "ScalarMaterialInput", "VectorMaterialInput", "Vector2MaterialInput") and size >= 36:
                    e = a.i32(); oi = a.i32(); nm = s.name(); m = [a.i32() for _ in range(5)]
                    return ("in", e, oi, nm, "".join(c for c, q in zip("RGBA", m[1:]) if q) if m[0] else "")
                if st == "LinearColor": return tuple(round(a.f32(), 5) for _ in range(4))
                if st == "Vector4" and size == 32: return tuple(round(q, 6) for q in struct.unpack_from("<4d", a.b, a.p))
                if st == "Guid": return a.b[a.p:a.p + 16].hex()
                if not fl & 8: o = {}; s.tags(end, o); return o
                return "<%s %d>" % (st, size)
            if t == "ArrayProperty":
                n = a.i32()
                if types[1] == "StructProperty":
                    r = []
                    if s.v5 < 1012: s.name(); s.name(); a.p += 8; types = types[:2] + [s.name()]; a.p += 17
                    for _ in range(n):
                        if a.p >= end: break
                        if types[2] in ("ExpressionInput",): e = a.i32(); oi = a.i32(); nm = s.name(); m = [a.i32() for _ in range(5)]; r.append(("in", e, oi, nm, "".join(c for c, q in zip("RGBA", m[1:]) if q) if m[0] else "")); continue
                        if types[2] == "Guid": r.append(a.b[a.p:a.p + 16].hex()); a.p += 16; continue
                        o = {}; s.tags(end, o); r.append(o)
                    return r
                if types[1] == "ObjectProperty": return [("obj", a.i32()) for _ in range(n)]
                if types[1] == "NameProperty": return [s.name() for _ in range(n)]
                return "<array %s %d>" % (types[1], n)
        except Exception as e:  # noqa: BLE001
            return "<%s: %s>" % (t, e)
        return "<%s %d>" % (t, size)


SKIP = {"MaterialExpressionEditorX", "MaterialExpressionEditorY", "MaterialExpressionGuid", "ExpressionGUID", "Material", "Function", "bRealtimePreview", "bCommentBubbleVisible", "bCollapsed", "bShowOutputNameOnPin",
        "bHidePreviewWindow", "Group", "SortPriority", "GraphNode", "SubgraphExpression", "Desc", "Id", "PreviewValue", "bPreviewIsRootNode", "NodeColor", "Text", "SizeX", "SizeY", "ParameterName", "Description",
        "FunctionInputs", "FunctionOutputs", "bUsePreviewValueAsDefault", "Outputs", "bShowTextureInputs", "bSavedShowTextureInputs"}


def dump(path, only=None, width=230):
    s = Asset(path); print("##", s.package, "UE5 version", s.v5, "exports", len(s.exports)); short = {}
    for i, e in enumerate(s.exports): short[i + 1] = "#%d" % (i + 1)

    def show(v):
        if isinstance(v, tuple) and v and v[0] == "in":
            if v[1] == 0: return "-"
            return "%s%s%s" % (short.get(v[1], "?"), ("." + (v[3] if v[3] != "None" else "o%d" % v[2])) if v[2] or v[3] != "None" else "", ":" + v[4] if v[4] else "")
        if isinstance(v, tuple) and v and v[0] == "obj": return s.path(v[1]).split(".")[-1] if v[1] < 0 else "%s" % s.ref(v[1])
        return str(v)
    for i, e in enumerate(s.exports):
        if not str(e["cls"]).startswith("MaterialExpression") and str(e["cls"]) not in ("Material", "MaterialFunction", "MaterialInstanceConstant", "MaterialEditorOnlyData", "MaterialFunctionEditorOnlyData"): continue
        if e["cls"] == "MaterialExpressionComment": continue
        p = s.props(i); line = ["#%d %s" % (i + 1, str(e["cls"]).replace("MaterialExpression", ""))]
        if "ParameterName" in p: line.append("'%s'" % p["ParameterName"])
        for k, v in p.items():
            if k in SKIP or k in ("ExpressionCollection", "EditorComments", "StateId", "ThumbnailInfo", "LightingGuid"): continue
            if k == "Expressions" or k == "FunctionExpressions": continue
            line.append("%s=%s" % (k, show(v)))
        if "FunctionInputs" in p:
            f = p["FunctionInputs"]; line.append("in(" + ", ".join(show(q.get("Input", "?")) for q in f if isinstance(q, dict)) + ")" if isinstance(f, list) else str(f))
        t = "  ".join(line)
        if only is None or any(o.lower() in t.lower() for o in only): print(t[:width] if width else t)
    return s


if __name__ == "__main__":
    dump(sys.argv[1], sys.argv[2:] or None)
