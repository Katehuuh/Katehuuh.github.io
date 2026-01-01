"""An outfit's wardrobe tile from a native render of it on the default body (mwh.outfit <item>, mwh.framing body, mwh.hud 0, mwh.shot):
a square around the garment (shoulders to below the hem, the arms' start), scaled to 256 px, for Tools/editor/wardrobe_tiles.py.
    python outfit_tile.py <shot.png> <out folder> <item> [x y size]
Needs Pillow."""
import os
import sys

from PIL import Image


def main():
    shot, out, item = sys.argv[1], sys.argv[2], sys.argv[3]
    x, y, size = (int(v) for v in sys.argv[4:7]) if len(sys.argv) >= 7 else (685, 135, 550)
    im = Image.open(shot).convert("RGB").crop((x, y, x + size, y + size)).resize((256, 256), Image.LANCZOS)
    os.makedirs(out, exist_ok=True)
    path = os.path.join(out, "tile_%s.png" % item)
    im.save(path)
    print(path)


if __name__ == "__main__":
    main()
