"""P5: the index of every validation image (absolute paths), Saved/P5/validate/index.md.

  python -I p5_index.py [--root <Saved/P5/validate>]

Sheets first (what each shows, and the review finding an image answers: "FIXED", "NOT FIXED", "DISPUTED" or "CHECK"),
then every single frame by folder (native, web, editor references), then the studies and the frames the review fixes
replaced (_superseded).
"""
import argparse
import sys
from pathlib import Path

SHEETS = {
    "sheet_hair_native.jpg": "Seven hair setups (short curly, long straight, beard, braids, bald with brows, afro, cards) x seven shots, native",
    "sheet_hair_web.jpg": "The same in the browser (desktop tier). FIXED (cards in the browser): the cards row",
    "sheet_editor_vs_game_face.jpg": "the Creator (Ada: S1; Celeste, Walter: S8, captured with its own hair solver running: the hair settled as it hangs in the Creator), native, browser, face framing; H1 review round 1 build (the Creator's hair settings natively, hair voxels natively and in the browser, simulated hair). FIXED (H1): hair shading; FIXED (H1 r1): the reference (the earlier sheets compared simulated hair with the Creator's hair at rest); the P5 sheet is in _superseded/before_h1",
    "sheet_editor_vs_game_hairline.jpg": "the Creator (Ada: S1; Celeste, Walter: S8, captured with its own hair solver running: the hair settled as it hangs in the Creator), native, browser, hairline macro; H1 review round 1 build. The bangs hang over the brows as the Creator's settle (S8); NOT FIXED: the browser's strand texture (4 visibility samples, hair_texture_gate.md)",
    "sheet_editor_vs_game_profile.jpg": "the Creator (Ada: S1; Celeste, Walter: S8, captured with its own hair solver running: the hair settled as it hangs in the Creator), native, browser, profile; H1 review round 1 build. Walter's bob covers the ear as the Creator's settles (S8)",
    "sheet_editor_vs_game_eye.jpg": "the Creator (Ada: S1; Celeste, Walter: S8, captured with its own hair solver running: the hair settled as it hangs in the Creator), native, browser, eye macro (brows, lashes); H1 review round 1 build. NOT FIXED: Walter's upper lashes hang over the eye and lash strands cross Celeste's catchlight (where the lashes are bound: Docs/H1_HAIR_INTEGRATION.md, review round 1)",
    "sheet_editor_vs_game_lips.jpg": "the Creator (Ada: S1; Celeste, Walter: S8, captured with its own hair solver running: the hair settled as it hangs in the Creator), native, browser, lips macro (beard, mustache); H1 review round 1 build",
    "sheet_editor_vs_game_cheek.jpg": "the Creator (Ada: S1; Celeste, Walter: S8, captured with its own hair solver running: the hair settled as it hangs in the Creator), native, browser, cheek (peach fuzz); H1 review round 1 build",
    "sheet_editor_vs_game_body.jpg": "the Creator (Ada: S1; Celeste, Walter: S8, captured with its own hair solver running: the hair settled as it hangs in the Creator), native, browser, full body; H1 review round 1 build",
    "sheet_outfit_core_native.jpg": "Core Data outfit on eleven bodies: A pose, range of motion, walk (front, side), neck, and the collar in the range of motion and the walk through the neck camera; native. Review round 2: FIXED: collar holes, sunken necklines and walk notches (every transferred bone in the sections), black streaks in the sleeves (normals recalculated); DISPUTED: the shorts' tear in the walk and the armpit tears and skin through the sleeves where the Creator shows the same (outfit_pairs); NOT FIXED: a patch of skin at Walter's left cuff in the range of motion",
    "sheet_outfit_core_web.jpg": "The same in the browser. FIXED: browser and native skin the outfit alike (outfit_dumps.json); FIXED (review round 2): no browser-only skin at the armpits of heavy bodies at rest",
    "sheet_p5c_features_native.jpg": "Review round 2, native: baked groom textures (Walter; buzz cut and stubble in card mode), Grooms and Outfit hidden, search, picks, tile badges, highlights variation by name, eyelash Enable Grooms and picker, the outfit taken off during a fetch, after a body drag",
    "sheet_p5c_features_web.jpg": "The same in the browser",
    "sheet_p5c_drag_web.jpg": "Review round 2, browser harness frames through a body drag with the outfit on: the outfit hidden and the skin in Clay while dragged, back with the drag's fit; no loading sign for the refit. FIXED (Clay during body drags)",
    "sheet_p5c_cards_ui_web.jpg": "Review round 2, browser harness frames 1 s apart around the card mode's first use and through two body drags (the -Ui run). FIXED (first card-mode toggle blacking out the view; the loading band on every refit)",
    "sheet_p5c_realfail_web.jpg": "Review round 2, browser: real failed downloads (data files refused by the page's fetch layer): the outfit's container and the hair container from the start, and the hair container from 45 s on (a hair picked later): the compact loading sign, then the message in the viewport and the panel, the failed badge, what is worn after. FIXED (endless spinners and silent failures)",
    "sheet_p5c_realfail_late_before_web.jpg": "Review round 2, browser, before the stall rule: the hair container refused from 45 s on, Twisted Braids picked: its sign counted on (88 s and more; the engine retries each block for minutes). Superseded by sheet_p5c_realfail_web.jpg",
    "sheet_p5r3_net_preset_web.jpg": "Review round 3, browser at 50 Mbit/s (-NetPass), harness frames every 2-6 s after Walter's preset: the previous preset's grooms leave at once (no wrong character), the new ones come together 25 s later; FIXED (a preset building a wrong character); the brows and lashes, fetched first, still wait for the rest (NOT FIXED: the order of their appearance)",
    "sheet_p5r3_net_cards_web.jpg": "Review round 3, browser at 50 Mbit/s: the card mode's toggle, harness frames 2 s apart: strands until every atlas is in (1.2 s), then cards at full resolution from their first frame. FIXED (smeared low-mip cards while the atlases download)",
    "sheet_p5r3_realfail_part_body_web.jpg": "Review round 3, browser: one part file of the hair container refused (Twisted Braids fails, its tile marked; Short Pixie, stored in other parts, loads at 50 Mbit/s), and the body's files refused after the start (the body fails with its message, the outfit with it). FIXED (failures attributed to their own fetch; the body's first fetch had no failure rule)",
    "sheet_follow_native.jpg":"Hair on edited faces and bodies (rest, sculpt and randomize, body edit, rig expression, range of motion); native",
    "sheet_follow_web.jpg": "The same in the browser",
    "sheet_hair_colour_native.jpg": "Hair colour parameters on Celeste: preset, melanin/redness, ombre, highlights, dye; native",
    "sheet_hair_colour_web.jpg": "The same in the browser",
    "sheet_hair_study.jpg": "Hair lighting setups against the Creator (Creator | browser setup | voxels as the Creator | best deep-shadow variant). CHECK (hair shading finding): voxels match the Creator",
    "sheet_failure.jpg": "Native and browser: a body, a groom and an outfit that fail to load, the messages, what is worn after, picked again. FIXED (silent failures, endless sign)",
    "rebind_web.jpg": "Browser: hair before, 0.9 s and 6 s after a body commit with the re-bind on, then with it off (no gap either way: the re-bind is now off)",
    "body_arrival_web.jpg": "Browser: harness frames every 2 s while the body arrives with hair worn, then the face framed (hair stays on)",
}
REPORTS = {
    "hair_texture_gate.md": "H1 review round 1: the hair's strand texture against the Creator (luma mean, p95 and fine detail HF in boxes of hair; gate HF within 10 %, p95 within 5 %), natively and in the browser",
    "outfit_checks_native.md": "The outfit over the whole range of motion and the walk, checked on the CPU, native (vertices inside the body, edges stretched)",
    "outfit_checks_web.md": "The same in the browser",
    "outfit_dumps.json": "The fitted outfit native against browser, vertex for vertex: rest positions, the body it was fitted from, skin weights, posed",
    "outfit_gates/gates.md": "Review round 3: the garment's gates against the real Creator (fabric brightness and dE00 browser against native and against the Creator, skin through the garment at full resolution, dark dots); its verdict as measured",
    "net/net.md": "Review round 3: the browser on a 50 Mbit/s, 40 ms link: pick to first frame, bytes, the link's use, every frame gap over 0.5 s (the gate: none)",
}


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--root", default=str(Path(__file__).resolve().parent.parent / "Saved" / "P5" / "validate"))
    a = ap.parse_args()
    root = Path(a.root).resolve()
    lines = ["# P5 validation images", "", f"Root: `{root}`. Report: `{root.parent.parent.parent / 'Docs' / 'P5_HAIR_WARDROBE.md'}` (its",
             "\"Review findings\" section names the images each finding rests on).", "",
             "## Contact sheets", "", "| Image | What it shows |", "|---|---|"]
    for name, what in SHEETS.items():
        if (root / name).exists():
            lines.append(f"| `{root / name}` | {what} |")
    for extra in sorted(root.glob("*.jpg")):
        if extra.name not in SHEETS:
            lines.append(f"| `{extra}` | (other sheet) |")
    lines += ["", "## Reports", "", "| File | What it holds |", "|---|---|"]
    for name, what in REPORTS.items():
        if (root / name).exists():
            lines.append(f"| `{root / name}` | {what} |")
    groups = [("hair", "Hair setups (p5h_<setup>_<shot>)"), ("follow", "Hair following edits (p5f_<character>_<stage>_<view>)"),
              ("outfit", "The Core Data outfit on eleven bodies (p5o_core_<body>_<pose>_<view>)"),
              ("ui", "Panels, loading sign, hair colours, body drags (p5u_t*: harness frames 1 s apart), a size change (p5u_s*: harness frames)"),
              ("failure", "Items that fail to load (p5x_*)"), ("picks", "Ten hair tiles clicked 0.3 s apart (p5k_after) and 0.05 s apart (p5k_fast_after)"),
              ("memory", "Worst-case memory run (p5m_*)"),
              ("features", "Review round 2 (P5c): baked groom textures, hidden switches, search, picks, badges, highlights variation, eyelash controls, Clay during a drag (p5c_t*: harness frames 0.5 s apart), the card mode's first use (p5c_c*: harness frames 1 s apart)"),
              ("realfail", "Review round 2 (P5c): real failed downloads in the browser (data files refused by the page's fetch layer): the outfit's container (p5r_o*), the hair container from the start (p5r_h*) and from 45 s on (p5r_l*), harness frames 1 s apart"),
              ("outfit_pairs", "Review round 2 (P5c): the outfit close up, the real Creator | native | browser at the Creator reference's boxes (pairs_<body>.jpg, neck_all_poses.jpg)"),
              ("editor", "Creator editor references copied for the comparison (from MwhShowcase/Saved/Parity/editor)")]
    for folder, title in groups:
        base = root / folder
        if not base.exists():
            continue
        lines += ["", f"## {title}", ""]
        for sub in sorted([base] + [d for d in base.iterdir() if d.is_dir()]):
            files = sorted(list(sub.glob("*.png")) + list(sub.glob("*.jpg")))
            if not files:
                continue
            lines.append(f"- `{sub}` ({len(files)} images)")
            lines += [f"  - `{f}`" for f in files]
    # H1 (Docs/H1_HAIR_INTEGRATION.md): the hair voxels and the simulation, images outside this folder
    saved = root.parent.parent
    h1 = [(saved / "ParitySkin" / "sheets_h1", "the Creator | native | browser parity sheets on the H1 build (every pass and shot; *_crops: full resolution crops)"),
          (saved / "ParitySkin" / "sheets_h1_web_before_after", "the Creator | browser before H1 (r4) | browser on the H1 build"),
          (saved / "ParitySkin" / "sheets_h1r1", "H1 review round 1: the Creator (Celeste, Walter: its hair solver running, S8) | native | browser parity sheets"),
          (saved / "H1", "H1 checks: the animation videos and their contact sheets (anim/), the kinematic and voxel checks, before/after evidence; review round 1 in fix_r1/")]
    if any(p.exists() for p, _ in h1):
        lines += ["", "## H1: hair voxel lighting and hair simulation (Docs/H1_HAIR_INTEGRATION.md)", ""]
        for base, title in h1:
            if not base.exists():
                continue
            files = sorted(f for f in base.rglob("*") if f.suffix in (".jpg", ".mp4", ".md") or (f.suffix == ".png" and "frames_" not in str(f) and "_work" not in str(f)))
            lines.append(f"- `{base}`: {title} ({len(files)} files)")
            lines += [f"  - `{f}`" for f in files]
    for folder, title in [("hair_study_r1", "H1 review round 1: the Creator's Cinematic hair with one Epic value each (4 visibility samples, SH sky integration, 4 AO samples), natively at the rest guides (regions.md)"),
                          ("hair_study_hv","H1: the hair study's vox_epic setup natively on the H1 build (the engine's voxels, Epic's solver settling the hair; regions.md)"),
                          ("hair_study_web", "H1: the same shots in the browser with MwhHairVoxels and MwhHairSim (setup webvox; regions.md)"),
                          ("hair_study_hv_rest", "H1: natively, the grooms at their rest guides as the Creator's captures show them (no solver; regions.md)"),
                          ("hair_study_web_rest", "H1: in the browser, the grooms at their rest guides (MwhHairSim off; regions.md)"),
                          ("hair_study", "Hair lighting study: setups switched at runtime, natively (regions.md)"),
                          ("hair_study2", "Hair lighting study, deep shadow knobs (regions.md)"),
                          ("hair_study3", "Hair lighting study, coarse deep shadows (regions.md)"),
                          ("hair_tuning", "Hair lighting tuning before the review (A/B against the Creator's captures)"),
                          ("outfit_tuning", "Outfit fit tuning before the review (lift on/off, correctives, weight relaxation)")]:
        base = root / folder
        if not base.exists():
            continue
        lines += ["", f"## {title}", ""]
        if (base / "regions.md").exists():
            lines.append(f"- `{base / 'regions.md'}`")
        for sub in sorted([base] + [d for d in base.iterdir() if d.is_dir()]):
            files = sorted(list(sub.glob("*.png")) + list(sub.glob("*.jpg")))
            if files:
                lines.append(f"- `{sub}` ({len(files)} images)")
                lines += [f"  - `{f}`" for f in files if f.suffix == ".jpg"]
    sup = root / "_superseded"
    if sup.exists():
        lines += ["", "## Replaced by the review fixes (kept for the record)", ""]
        for f in sorted(p for p in sup.rglob("*") if p.is_file() and p.suffix in (".jpg", ".png")):
            lines.append(f"- `{f}`")
    for d in ("web_vs_native_hair", "web_vs_native_outfit", "web_vs_native_follow", "editor_vs_native_hair", "editor_vs_web_hair", "editor_floor"):
        if (root / d / "look.md").exists():
            lines += ["", f"Comparison `{root / d / 'look.md'}`"]
    (root / "index.md").write_text("\n".join(lines) + "\n", encoding="utf-8")
    print(root / "index.md")
    return 0


if __name__ == "__main__":
    sys.exit(main())
