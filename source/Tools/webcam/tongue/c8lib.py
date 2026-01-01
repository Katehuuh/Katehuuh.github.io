"""Shared helpers of the tongue network's training: the labelled frames, the module's rule, the scoring per clip and per person."""
import sys as _s, pathlib as _p; _s.path.insert(0, str(_p.Path(__file__).resolve().parent)); from paths import *
import json, sys
from pathlib import Path
import numpy as np
C7 = (TMP / "c7tongue"); C8 = WORK
PEOPLE = {k: v for k, v in json.load(open(WEBCAM / 'tongue_people.json')).items() if not k.startswith('_')}
PERSON = {c: p for p, cs in PEOPLE.items() for c in cs}
HARD = ['5518698', '8100588', '4720426', '6968777', '6968219', '8627666']     # cycle 7's six clips of people in no training (the dev set)
BEARDS = ['greybeard', '4586446']                                              # the two people with facial hair (kept out of every training here)

def temporal(p, on, off, ema=0.5, hold=2):
    out = np.zeros(len(p)); s = None; up = 0; st = False
    for i, v in enumerate(p):
        if np.isnan(v): v = 0.0
        s = v if s is None else ema * v + (1 - ema) * s
        up = up + 1 if s >= on else 0
        if up >= hold: st = True
        elif s < off: st = False
        out[i] = st
    return out

def new_labels():
    return {k: v for k, v in json.load(open(C7 / 'new' / 'labels_new.json')).items() if not k.startswith('_')}

def y_of(lab, n):
    y = np.zeros(n, np.int8); side = np.array([''] * n, dtype='<U1')
    for t in lab['tongue']:
        y[int(t[0]):int(t[1]) + 1] = 1
        if len(t) > 2: side[int(t[0]):int(t[1]) + 1] = t[2]
    for t in lab['ignore']: y[int(t[0]):int(t[1]) + 1] = -1
    return y, side

def table(M, p, on, off, groups=None, ema=0.5, hold=2, quiet=False):
    """M: the frames' table (clip, frame, y, ok, person in clip order); p: a probability per frame. The rule runs per clip.
    Returns {group: (tongue shown, tongue frames, other shown, other frames)} per clip, per person and in all."""
    res = {}
    clips = M['clip']; order = np.arange(len(clips))
    for c in dict.fromkeys(clips.tolist()):
        m = order[clips == c]; pp = np.where(M['ok'][m], p[m], 0.0)
        s = temporal(pp, on, off, ema, hold); y = M['y'][m]
        res[c] = (int(s[y == 1].sum()), int((y == 1).sum()), int(s[y == 0].sum()), int((y == 0).sum()))
    return res

def total(res, keys=None):
    a = np.array([v for k, v in res.items() if keys is None or k in keys]).reshape(-1, 4).sum(0)
    return a, 100 * a[0] / max(1, a[1]), 100 * a[2] / max(1, a[3])
