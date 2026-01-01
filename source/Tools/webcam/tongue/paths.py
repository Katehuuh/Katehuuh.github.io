"""The folders of the tongue network's training (Docs/CYCLE8.md, Tongue). Named in Tools/mwh_path.ps1: MWH_TONGUE_DATA holds c8/tongue
(the work folder), c7tongue and c6webcam (the labelled clips); MWH_TONGUE_CACHE a folder on a fast disk (6 GB, else inside the work folder)."""
import sys; from pathlib import Path
HERE = Path(__file__).resolve().parent; sys.path.insert(0, str(HERE.parents[1]))
from mwh_path import mwh_path
TMP = Path(mwh_path('MWH_TONGUE_DATA')); WORK = TMP / 'c8' / 'tongue'; C7 = TMP / 'c7tongue'; CLIP_LABELS = TMP / 'c6webcam' / 'data'
CACHE = Path(mwh_path('MWH_TONGUE_CACHE', True) or WORK / 'cache')
WEBCAM = HERE.parent; NETS = HERE.parents[2] / 'Content' / 'MwhWebcam'      # (Epic's networks as the page has them)
