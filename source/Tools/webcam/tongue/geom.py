"""Geometry shared by every picture of the training. U = the face's size from the landmarks: the larger of the eyes' outer corners apart and
1.35 times the eyes' middle to the mouth's middle (a turned head shortens one, a tilted head the other). Epic's points 894 -> 924 run left
to right on an UPRIGHT face, so their direction is the face's own level at any roll (no sorting: cycle 7 sorted them by x)."""
import sys as _s, pathlib as _p; _s.path.insert(0, str(_p.Path(__file__).resolve().parent)); from paths import *
import math, numpy as np, cv2
EA, EB, LIP0, LIP1 = 894, 924, 838, 894
WIDE, STORE = 1.8, 208          # the stored picture: a square of 1.8 U round the lip line's centre, 208 pixels

def unit(lm):
    a, b = lm[EA], lm[EB]; c = lm[LIP0:LIP1].mean(0)
    return max(float(np.hypot(*(b - a))), 1.35 * float(np.hypot(*((a + b) / 2 - c))))

def mouth_w(lm): return float(np.hypot(*(lm[LIP0] - lm[LIP0 + 28])))

def square(lm, side, size):
    a, b = lm[EA].astype(np.float64), lm[EB].astype(np.float64)
    d = b - a; ex = d / max(1e-6, np.hypot(*d)); c = lm[LIP0:LIP1].astype(np.float64).mean(0); k = side / size
    ux, uy = ex * k, np.array([-ex[1], ex[0]]) * k; t = c - ux * size / 2 - uy * size / 2
    return np.array([[ux[0], uy[0], t[0]], [ux[1], uy[1], t[1]]])

def cut(img, lm, side, size, ss=2):
    """bilinear at ss x the size, then averaged: what the module's shader does with ss*ss taps a pixel"""
    A = square(lm, side, size * ss)
    A[:, 2] += (A[:, 0] + A[:, 1]) * 0.5            # pixel centres
    c = cv2.warpAffine(img, A, (size * ss, size * ss), flags=cv2.INTER_LINEAR | cv2.WARP_INVERSE_MAP, borderMode=cv2.BORDER_CONSTANT)
    return cv2.resize(c, (size, size), interpolation=cv2.INTER_AREA) if ss > 1 else c

def wait_ram(gb=5.0):
    """waits until more than gb GB of memory are free (these scripts take no lock)"""
    import ctypes, time
    class M(ctypes.Structure): _fields_ = [('l', ctypes.c_ulong), ('load', ctypes.c_ulong)] + [(f'x{i}', ctypes.c_ulonglong) for i in range(7)]
    while True:
        m = M(); m.l = ctypes.sizeof(M); ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(m))
        if m.x1 / 2 ** 30 > gb: return
        time.sleep(10)
