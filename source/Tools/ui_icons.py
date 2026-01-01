"""Renders the Creator's SVG icons to PNG files the game reads on demand (Content/MwhUi), with Chrome's own SVG renderer.

The Creator's rail tabs (Ribbon_*), its tools (Tools_*, the sub-tools' dot), the Move tool's gizmo modes, the tile state badges, the preset
tile's head icon, the Blend tool's silhouette and camera buttons, and the engine's own icons the Creator uses (its export icon, the debug
menu's visibility eye, the view modes' lit and unlit cubes, the close cross, the colour picker's themes and recents, the reset arrow) are SVG files: in the MetaHumanCharacter plugin's Content/UI
folder, or in the engine's Slate folders. The game draws PNG pictures (Source/MetaWebHuman/MwhUiImages.cpp), so each icon is rendered here at
twice the size the panel draws it, on a transparent background, headless.

Usage: python -I Tools/ui_icons.py [--engine <UE root>] [--out <project>/Content/MwhUi]   (the web harness's Python: Playwright)
"""
import argparse
import json
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
PLUGIN_UI = "Engine/Plugins/MetaHuman/MetaHumanCharacter/Content/UI"
CORE = "Engine/Content/Slate/Starship/Common"
EDITOR = "Engine/Content/Editor/Slate/Starship/Common"
SCALE = 2

# (SVG under the engine root, PNG under Content/MwhUi without its extension, the size the panel draws it in px or None for the SVG's own)
ICONS = [
    # the Move tool's gizmo modes, the tile state badges, the preset tile's head icon (round 6)
    (PLUGIN_UI + "/Icons/ScreenSpaceMove.svg", "Icons/ScreenSpaceMove", None),
    (PLUGIN_UI + "/Icons/Manipulator_Translate.svg", "Icons/Manipulator_Translate", None),
    (PLUGIN_UI + "/Icons/Manipulator_Rotate.svg", "Icons/Manipulator_Rotate", None),
    (PLUGIN_UI + "/Icons/Manipulator_Scale.svg", "Icons/Manipulator_Scale", None),
    (PLUGIN_UI + "/Icons/ContentActive_16.svg", "Icons/ContentActive", None),
    (PLUGIN_UI + "/Icons/ContentAvailable_16.svg", "Icons/ContentAvailable", None),
    (PLUGIN_UI + "/Icons/ContentChecked_16.svg", "Icons/ContentChecked", None),
    (PLUGIN_UI + "/Icons/ContentDirty_12.svg", "Icons/ContentDirty", None),
    (PLUGIN_UI + "/Icons/ThumbnailType.svg", "Icons/ThumbnailType", None),
    # the rail (MetaHumanCharacterEditorStyle.cpp: LoadPresetsTools ... LoadExportTools; the category column draws them at 20 px)
    (PLUGIN_UI + "/Icons/Ribbon_Library.svg", "Rail/Ribbon_Library", (20, 20)),
    (PLUGIN_UI + "/Icons/Ribbon_Import.svg", "Rail/Ribbon_Import", (20, 20)),
    (PLUGIN_UI + "/Icons/Ribbon_Body.svg", "Rail/Ribbon_Body", (20, 20)),
    (PLUGIN_UI + "/Icons/Ribbon_Materials.svg", "Rail/Ribbon_Materials", (20, 20)),
    (PLUGIN_UI + "/Icons/Ribbon_HairAndClothing.svg", "Rail/Ribbon_HairAndClothing", (20, 20)),
    (CORE + "/export.svg", "Rail/Export", (20, 20)),
    (PLUGIN_UI + "/Icons/Toolbar_AddRigFull.svg", "Rail/Rig", (20, 20)),
    # the tools of a tab and the sub-tools (the slim palette toolbar draws every icon at 20 px)
    (PLUGIN_UI + "/Icons/Tools_Body_Model.svg", "Tools/Tools_Body_Model", (20, 20)),
    (PLUGIN_UI + "/Icons/Tools_Body_Blend.svg", "Tools/Tools_Body_Blend", (20, 20)),
    (PLUGIN_UI + "/Icons/Tools_Head_Model.svg", "Tools/Tools_Head_Model", (20, 20)),
    (PLUGIN_UI + "/Icons/ScreenSpaceMove.svg", "Tools/ScreenSpaceMove", (20, 20)),
    (PLUGIN_UI + "/Icons/Manipulator_SculptHead.svg", "Tools/Manipulator_SculptHead", (20, 20)),
    (PLUGIN_UI + "/Icons/Tools_Materials_Skin.svg", "Tools/Tools_Materials_Skin", (20, 20)),
    (PLUGIN_UI + "/Icons/Tools_Materials_Eyes.svg", "Tools/Tools_Materials_Eyes", (20, 20)),
    (PLUGIN_UI + "/Icons/Tools_HnC_Selection.svg", "Tools/Tools_HnC_Selection", (20, 20)),
    (PLUGIN_UI + "/Icons/Tools_HnC_Details.svg", "Tools/Tools_HnC_Details", (20, 20)),
    (CORE + "/export.svg", "Tools/Export", (20, 20)),
    (PLUGIN_UI + "/Icons/SubTools_Dot.svg", "Tools/SubTools_Dot", (20, 20)),
    # the Import palette's four tools (From DNA and From Identity are 32 px pictures, RASTER below)
    (PLUGIN_UI + "/Icons/Tools_Import_FromTemplate.svg", "Tools/Tools_Import_FromTemplate", (20, 20)),
    (PLUGIN_UI + "/Icons/Tools_Import_FromCustomMesh.svg", "Tools/Tools_Import_FromCustomMesh", (20, 20)),
    # the Blend tool (SMetaHumanCharacterEditorBlendToolPanel): the silhouette (197 x 310) and its camera buttons (24), the slots' close
    # cross (16), at the size the panel draws them (the tool at 0.62 of the Creator's, SMwhCreatorPanel::BlendSlotsRow)
    (PLUGIN_UI + "/Common/BlendTool_Human.svg", "Common/BlendTool_Human", (122, 192)),
    (PLUGIN_UI + "/Common/Camera.svg", "Common/Camera", (16, 16)),
    (CORE + "/close.svg", "Common/Close", (12, 12)),
    # the viewport toolbar: View Modes (the lit and unlit cubes), Debug (the visibility eye), the overlay toggle (the keyboard)
    (EDITOR + "/LitCube.svg", "Viewport/ViewportLit", (16, 16)),
    (EDITOR + "/UnlitCube.svg", "Viewport/ViewportUnlit", (16, 16)),
    (EDITOR + "/Visibility.svg", "Viewport/ViewportDebug", (16, 16)),
    (PLUGIN_UI + "/Icons/Keyboard.svg", "Viewport/ViewportKeyboard", (16, 16)),
    # the colour picker (SColorPicker): the colour themes button on and off (20) and the Recents theme's icon (16); the reset-to-default icon
    # (PropertyWindow.DiffersFromDefault) the Blend tool's Reset Head and Reset Body put before their text
    (CORE + "/ColorThemes_20.svg", "Icons/ColorThemes", (20, 20)),
    (CORE + "/ColorThemesOff_20.svg", "Icons/ColorThemesOff", (20, 20)),
    (CORE + "/Recent.svg", "Icons/Recent", (16, 16)),
    (EDITOR + "/ResetToDefault.svg", "Icons/ResetToDefault", (16, 16)),
]

# (PNG pictures of the plugin, PNG under Content/MwhUi without its extension, the size the panel draws it in px): scaled, not rendered
RASTER = [
    (PLUGIN_UI + "/Icons/Tools_Import_FromDNA.png", "Tools/Tools_Import_FromDNA", (20, 20)),
    (PLUGIN_UI + "/Icons/Tools_Import_FromIdentity.png", "Tools/Tools_Import_FromIdentity", (20, 20)),
]


def local(name):
    paths = os.path.join(HERE, "local_paths.json")
    with open(paths, encoding="utf-8-sig") as f:
        return json.load(f)[name]


def sized(svg, width, height):
    """the SVG with its root element sized to width x height (its viewBox scales the drawing; a file without one keeps its own box)"""
    match = re.search(r"<svg\b[^>]*>", svg)
    head = match.group(0)
    own_w = re.search(r'\swidth="([\d.]+)"', head)
    own_h = re.search(r'\sheight="([\d.]+)"', head)
    new = re.sub(r'\s(width|height)="[^"]*"', "", head)
    if "viewBox" not in new and own_w and own_h:
        new = new[:-1] + ' viewBox="0 0 %s %s">' % (own_w.group(1), own_h.group(1))
    new = new[:-1] + ' width="%d" height="%d">' % (width, height)
    return svg[:match.start()] + new + svg[match.end():]


def own_size(svg):
    head = re.search(r"<svg\b[^>]*>", svg).group(0)
    w = re.search(r'\swidth="([\d.]+)"', head)
    h = re.search(r'\sheight="([\d.]+)"', head)
    if w and h:
        return int(float(w.group(1))), int(float(h.group(1)))
    box = re.search(r'viewBox="[\d.\-]+ [\d.\-]+ ([\d.]+) ([\d.]+)"', head)
    return int(float(box.group(1))), int(float(box.group(2)))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--engine", default=local("MWH_ENGINE"))
    ap.add_argument("--out", default=os.path.join(HERE, "..", "Content", "MwhUi"))
    args = ap.parse_args()
    out = os.path.abspath(args.out)
    from playwright.sync_api import sync_playwright
    count = 0
    with sync_playwright() as pw:
        browser = pw.chromium.launch(executable_path=local("PROBE_CHROME"), headless=True, args=["--mute-audio"])
        page = browser.new_page()
        for source, name, size in ICONS:
            path = os.path.join(args.engine, *source.split("/"))
            if not os.path.exists(path):
                print("missing", path)
                continue
            svg = open(path, encoding="utf-8").read()
            width, height = size or own_size(svg)
            width, height = width * SCALE, height * SCALE
            svg = sized(svg, width, height)
            page.set_viewport_size({"width": width, "height": height})
            page.set_content('<html><body style="margin:0;background:transparent">%s</body></html>' % svg)
            target = os.path.join(out, *name.split("/")) + ".png"
            os.makedirs(os.path.dirname(target), exist_ok=True)
            page.screenshot(path=target, omit_background=True, clip={"x": 0, "y": 0, "width": width, "height": height})
            count += 1
        browser.close()
    if RASTER:
        from PIL import Image
        for source, name, size in RASTER:
            path = os.path.join(args.engine, *source.split("/"))
            if not os.path.exists(path):
                print("missing", path)
                continue
            target = os.path.join(out, *name.split("/")) + ".png"
            os.makedirs(os.path.dirname(target), exist_ok=True)
            Image.open(path).convert("RGBA").resize((size[0] * SCALE, size[1] * SCALE), Image.LANCZOS).save(target)
            count += 1
    print("%d icons in %s" % (count, out))


if __name__ == "__main__":
    sys.exit(main())
