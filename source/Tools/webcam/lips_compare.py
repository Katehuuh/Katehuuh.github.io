"""The character's lips against the camera's (Docs/CYCLE6.md, Webcam tongue and lips): Epic's head network's landmarks on the camera's
video and on the recorded game (both from mouth_data.py), aligned by the mouth's opening (the camera's video loops: every offset is tried),
then per frame in eye distances, level with the eyes and from the mouth corners' middle: the outer upper and lower lip's middle, the inner
lower lip's middle and the inner opening. Prints them over the frames where the camera's mouth is widest, and a strip of the widest pairs.
  python -I Tools/webcam/lips_compare.py <camera.npz> <game.npz> [--top 0.05] [--strip out.jpg] [--neutral] [--mirror]
--neutral: each side less its own rest (its frames with the mouth shut), for a person against a character of another face."""
import argparse
import numpy as np

LIPS, EYE_A, EYE_B = 838, 838 + 56, 838 + 86
INNER_U, INNER_L = range(980, 1110), range(1110, 1230)

def measures(lm):
    """per frame: outer upper, outer lower, inner upper, inner lower middles (eye units, down positive, from the corners' middle)"""
    out = np.full((len(lm), 4), np.nan)
    for i, p in enumerate(lm):
        if np.isnan(p[0, 0]): continue
        p = p.astype(np.float64)
        a, b = p[EYE_A], p[EYE_B]
        if b[0] < a[0]: a, b = b, a
        ex = b - a; e = np.hypot(*ex); c, s = ex / e
        o = (p[LIPS] + p[LIPS + 28]) / 2
        def lv(q): d = q - o; return np.stack([(d[..., 0] * c + d[..., 1] * s) / e, (-d[..., 0] * s + d[..., 1] * c) / e], -1)
        up, lo = lv(p[LIPS + 14]), lv(p[LIPS + 42])
        iu = lv(p[list(INNER_U)]); il = lv(p[list(INNER_L)])
        cx = (lv(p[LIPS])[0] + lv(p[LIPS + 28])[0]) / 2
        out[i] = [up[1], lo[1], iu[np.argmin(abs(iu[:, 0] - cx)), 1], il[np.argmin(abs(il[:, 0] - cx)), 1]]
    return out

def main():
    ap = argparse.ArgumentParser(); ap.add_argument('camera'); ap.add_argument('game'); ap.add_argument('--top', type=float, default=0.05)
    ap.add_argument('--strip', default=''); ap.add_argument('--neutral', action='store_true'); ap.add_argument('--first', type=int, default=0)
    a = ap.parse_args()
    C, G = np.load(a.camera), np.load(a.game)
    mc, mg = measures(C['lm']), measures(G['lm'])
    gc, gg = mc[:, 3] - mc[:, 2], mg[:, 3] - mg[:, 2]   # (the inner opening)
    L = len(gc); best = (-2, 0)
    for o in range(L):
        idx = (np.arange(len(gg)) + o) % L
        ok = ~np.isnan(gg) & ~np.isnan(gc[idx])
        if ok.sum() < 100: continue
        r = np.corrcoef(gg[ok], gc[idx][ok])[0, 1]
        if r > best[0]: best = (r, o)
    r, o = best
    idx = (np.arange(len(gg)) + o) % L
    cam, game = mc[idx], mg
    ok = ~np.isnan(cam[:, 0]) & ~np.isnan(game[:, 0])
    if a.neutral:
        for m in (cam, game):
            rest = ok & (m[:, 3] - m[:, 2] < np.nanpercentile(m[ok, 3] - m[ok, 2], 20))
            m -= np.nanmedian(m[rest], 0)
    open_ = cam[:, 3] - cam[:, 2]
    thr = np.nanpercentile(open_[ok], 100 * (1 - a.top))
    wide = ok & (open_ >= thr)
    names = ['outer upper', 'outer lower', 'inner upper', 'inner lower']
    print(f'aligned: offset {o} frames, r {r:.3f}; widest {wide.sum()} frames (camera opening over {thr:.3f} eye)')
    for k, n in enumerate(names):
        print(f'  {n:>11}: camera {np.mean(cam[wide, k]):+.3f}  game {np.mean(game[wide, k]):+.3f}  game - camera {np.mean(game[wide, k] - cam[wide, k]):+.3f} eye')
    print(f'  inner opening: camera {np.mean(open_[wide]):.3f}  game {np.mean(game[wide, 3] - game[wide, 2]):.3f} eye;'
          f' all frames r {np.corrcoef(open_[ok], (game[:, 3] - game[:, 2])[ok])[0, 1]:.3f}')
    if a.strip:
        from PIL import Image, ImageDraw
        sel = np.where(wide)[0]
        sel = sel[np.argsort(-open_[sel])][:8]
        W = Image.new('RGB', (8 * 96, 2 * 96 + 14), (30, 30, 30)); dr = ImageDraw.Draw(W)
        for k, i in enumerate(sorted(sel)):
            W.paste(Image.fromarray(C['big'][idx[i]]), (k * 96, 0)); W.paste(Image.fromarray(G['big'][i]), (k * 96, 96))
            dr.text((k * 96 + 2, 194), str(i), fill=(255, 255, 0))
        W.save(a.strip, quality=90); print('strip', a.strip)
    np.savez(a.game.replace('.npz', '_lips.npz'), cam=cam, game=game, ok=ok, offset=o)

if __name__ == '__main__':
    main()
