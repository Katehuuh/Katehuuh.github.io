"""Writes the job file of MwhWardrobeData -Mode=LegacyGarments from the retrieval project's data (Docs/CONTENT_ROUND.md):

  python -I Tools/legacy_garment_jobs.py <legacy_garment_catalogue.json> <garment_inspect.json> <presets manifest.json> <out jobs.json>

The catalogue (what garments exist per legacy body type, who wears them) and the inspection (what each garment's material instance
holds, and every character's own instance of it: its colours) come from the retrieval project (Tools/editor/legacy_garment_inspect.py).
The job file holds:
  garments  per garment (Cargopants ...): its slot (top, bottom, shoes) and one variant per legacy body type (the source mesh and
            material instance), with the colour looks found among the characters wearing it
  sets      per distinct (body type, top, bottom, shoes) a legacy preset wears: the three garments as one outfit, for the presets
  presets   per legacy preset: its set and the colour values each of its garments has (the character's own material instances)
Characters of your own (a name that MWH_EXCLUDE_CHARACTERS matches, or one whose catalogue entry says owner or project) are test inputs and are left out of every list."""
import json
import re
import sys

import os
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from mwh_path import mwh_path  # noqa: E402
# characters of your own (their catalogue entry says owner or project, or MWH_EXCLUDE_CHARACTERS, a regex, matches their name): test inputs,
# never in a build. MWH_EXCLUDE_CHARACTERS is an environment variable or a key of Tools/local_paths.json (Tools/mwh_path.ps1): set it on a
# machine whose catalogue lists characters of your own without the owner/project mark, or their looks go into the garments' lists
_EXTRA = mwh_path("MWH_EXCLUDE_CHARACTERS", optional=True)
OWN = re.compile(r"\((owner|project)" + ("|" + _EXTRA if _EXTRA else ""), re.I)
COLOUR_VECTORS = ("diffuse_color_1", "diffuse_color_2", "B_diffuse_color_1", "C_color")
SCALARS = ("C_roughness value", "c_metalness value", "Metallic", "RoughnessMap_MultValue")


def look_values(inst, master):
    """A character's colours of a garment: its overrides over the master's own"""
    v = dict(master.get("vectors", {}))
    v.update(inst.get("vectors", {}))
    s = dict(master.get("scalars", {}))
    s.update(inst.get("scalars", {}))
    return {"vectors": {k: v[k][:3] for k in COLOUR_VECTORS if k in v}, "scalars": {k: s[k] for k in SCALARS if k in s}}


def main(argv):
    catalogue = json.load(open(argv[0], encoding="utf-8"))
    inspect = json.load(open(argv[1], encoding="utf-8"))
    manifest = json.load(open(argv[2], encoding="utf-8"))
    out = argv[3]
    preset_names = [p["name"] for p in manifest["presets"]]
    by_parent = {}
    for ch, lst in inspect["instances"].items():
        if OWN.search(ch):
            continue
        for i in lst:
            by_parent.setdefault(i.get("parent"), []).append((ch, i))
    meshes = inspect["meshes"]
    garments = {}
    for g in catalogue["garments"]:
        if not g.get("has_mesh"):
            continue
        m = meshes[g["key"]]
        material = m["slots"][0]["material"] if m["slots"] else None
        entry = garments.setdefault(g["garment"], {"garment": g["garment"], "type": g["type"], "variants": []})
        entry["variants"].append({"key": g["key"], "body_type": g["body_type"], "gender": g["gender"], "mesh": g["main_mesh"],
                                  "slots": [s["material"] for s in m["slots"]], "lods": m["lods"], "skeleton": m["skeleton"], "verts": m["verts"],
                                  "worn_by": [w for w in g.get("worn_by", []) if not OWN.search(w)]})
    materials = {}
    for path, master in inspect["masters"].items():
        looks = []
        for ch, inst in by_parent.get(path, []):
            looks.append(dict(look_values(inst, master), character=ch))
        materials[path] = {"vectors": master.get("vectors", {}), "scalars": master.get("scalars", {}),
                           "textures": {k: v for k, v in (master.get("textures") or {}).items() if v},
                           "root": master.get("root"), "looks": looks}
    # what each legacy preset wears
    worn = {}
    for g in catalogue["garments"]:
        if not g.get("has_mesh"):
            continue
        for w in g.get("worn_by", []):
            if OWN.search(w):
                continue
            worn.setdefault(w, {})[g["type"]] = g
    sets, presets = {}, []
    for name in preset_names:
        parts = worn.get(name)
        if not parts:
            # (the 2021 variants of the Creator's names are in the catalogue under the bare name)
            continue
        order = [t for t in ("top", "bottom", "shoes") if t in parts]
        body = parts[order[0]]["body_type"]
        key = body + "_" + "_".join(parts[t]["garment"] for t in order)
        sets.setdefault(key, {"name": key, "body_type": body, "parts": [{"type": t, "garment": parts[t]["garment"], "key": parts[t]["key"],
                                                                         "mesh": parts[t]["main_mesh"]} for t in order]})
        looks = {}
        for t in order:
            mat = meshes[parts[t]["key"]]["slots"][0]["material"]
            mine = [i for ch, i in by_parent.get(mat, []) if ch == name]
            if mine:
                looks[t] = look_values(mine[0], inspect["masters"][mat])
        presets.append({"preset": name, "set": key, "looks": looks})
    json.dump({"garments": sorted(garments.values(), key=lambda x: x["garment"]), "materials": materials, "sets": sorted(sets.values(), key=lambda x: x["name"]),
               "presets": presets}, open(out, "w", encoding="utf-8"), indent=1)
    print("garments %d, variants %d, materials %d, looks %d, sets %d, presets with clothes %d of %d" % (
        len(garments), sum(len(g["variants"]) for g in garments.values()), len(materials), sum(len(m["looks"]) for m in materials.values()), len(sets), len(presets), len(preset_names)))


if __name__ == "__main__":
    main(sys.argv[1:])
