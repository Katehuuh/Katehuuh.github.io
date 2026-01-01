"""The packages to migrate from the retrieval project for the legacy garments (Docs/REPRODUCE.md section 6, step 8): every garment mesh
the catalogue names (main_mesh) and every texture the garments' master materials name (garment_inspect.json, "masters"; their
instances' textures come with them as dependencies). Prints them joined by '|', the form Tools/editor/migrate_from_project.py takes
after its destination and report. The list it makes from the catalogue the published build used is the one the garments were migrated with
(108 meshes, 130 textures; 558 packages with their dependencies).
Usage: python -I Tools/legacy_garment_roots.py <legacy_garment_catalogue.json> <garment_inspect.json> [--out <file>]"""
import json
import sys


def textures(node, under=False, out=None):
    out = set() if out is None else out
    if isinstance(node, dict):
        for k, v in node.items():
            textures(v, under or k == "textures", out)
    elif isinstance(node, list):
        for v in node:
            textures(v, under, out)
    elif isinstance(node, str) and under and node.startswith("/Game/"):
        out.add(node.split(".")[0])
    return out


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    out = sys.argv[sys.argv.index("--out") + 1] if "--out" in sys.argv else None
    catalogue = json.load(open(args[0], encoding="utf-8"))
    inspect = json.load(open(args[1], encoding="utf-8"))
    meshes = sorted({g["main_mesh"].split(".")[0] for g in catalogue["garments"] if g.get("main_mesh")})
    roots = meshes + sorted(textures(inspect["masters"]) - set(meshes))
    text = "|".join(roots)
    if out:
        with open(out, "w", encoding="utf-8") as f:
            f.write(text)
    else:
        print(text)
    print(f"{len(meshes)} meshes, {len(roots) - len(meshes)} textures", file=sys.stderr)


if __name__ == "__main__":
    main()
