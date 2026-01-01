"""People apart: by the photo's owner (Flickr author), never by picture. test = the untouched people, scored once at the very end."""
import sys as _s, pathlib as _p; _s.path.insert(0, str(_p.Path(__file__).resolve().parent)); from paths import *
import json, hashlib; from pathlib import Path
M = json.load(open((WORK / 'pool' / 'meta.json')))
def split_of(i):
    if '_' in i: return 'train'          # generated pictures (z1_, z2_, q2_...): people who do not exist
    a = M[i][1] if i in M else 'id' + i
    h = int(hashlib.md5(a.encode('utf-8')).hexdigest(), 16) % 100
    return 'test' if h < 15 else 'val' if h < 25 else 'train'
