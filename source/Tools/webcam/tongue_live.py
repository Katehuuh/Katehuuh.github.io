"""The tongue the webcam module wrote (its trace: Web/mwh-webcam.mjs with ?mwhcam_trace=1 or webcam_test.html) against a clip's labels
(tongue_data.py's labels file: tongue frames at 15 a second). The fake camera loops the clip from a start the page does not know: every
offset (1/30 s steps) is tried and the one that best separates the labelled tongue frames is kept (with no tongue in the clip: none).
Prints the share of the tongue frames and of the other frames with tongueOut over 0.3, the longest false run, the model's time a call.
  python -I Tools/webcam/tongue_live.py <console.log> --loop <seconds> [--labels labels.json --clip <id>] [--skip 45] [--lead 0]
(--lead: seconds of the video before the labelled clip, e.g. a neutral lead added.) Docs/CYCLE6.md, Webcam tongue and lips."""
import argparse, json
import numpy as np

def main():
    ap = argparse.ArgumentParser(); ap.add_argument('log'); ap.add_argument('--loop', type=float, required=True)
    ap.add_argument('--labels', default=''); ap.add_argument('--clip', default=''); ap.add_argument('--skip', type=int, default=45)
    ap.add_argument('--lead', type=float, default=0); ap.add_argument('--names', default='Content/MwhWebcam/webcam_tables.json')
    a = ap.parse_args()
    names = json.load(open(a.names))['raw_names']; ti = names.index('CTRL_expressions_tongueOut')
    fr = []
    for line in open(a.log, encoding='utf-8', errors='replace'):
        at = line.find('WEBCAM F {')
        if at >= 0: fr.append(json.loads(line[at + 9:]))
    fr = [f for f in fr[a.skip:] if not f.get('calib')]
    if not fr: print('no traced frames'); return
    t = np.array([(f['cap'] - fr[0]['cap']) / 1000 for f in fr]); v = np.array([f['c'][ti] for f in fr])
    tms = [f['tms'] for f in fr if f.get('tms') is not None]
    win, ign = [], []
    if a.labels:
        L = json.load(open(a.labels, encoding='utf-8'))[a.clip]
        win = [(x[0] / 15 + a.lead, (x[1] + 1) / 15 + a.lead) for x in L['tongue']]
        ign = [(x[0] / 15 + a.lead, (x[1] + 1) / 15 + a.lead) for x in L['ignore']]
    def split(off):
        vt = (t + off) % a.loop
        inside = np.zeros(len(t), bool); skip = np.zeros(len(t), bool)
        for s, e in win: inside |= (vt >= s) & (vt < e)
        for s, e in ign: skip |= (vt >= s) & (vt < e)
        return inside & ~skip, ~inside & ~skip
    best = 0.0
    if win:
        sc = -1e9
        for k in range(int(a.loop * 30)):
            i, o = split(k / 30)
            if i.any() and o.any():
                s = v[i].mean() - v[o].mean()
                if s > sc: sc, best = s, k / 30
    i, o = split(best)
    on = v > 0.3
    run = longest = 0
    for x, y in zip(on, o):
        run = run + 1 if (x and y) else 0; longest = max(longest, run)
    fps = len(t) / max(t[-1] - t[0], 1e-6)
    print(f'{a.clip or a.log}: {len(t)} frames ({fps:.1f} a second), offset {best:.2f} s; tongue frames shown '
          f'{100 * on[i].mean() if i.any() else float("nan"):.1f} % of {i.sum()}; others shown {100 * on[o].mean():.1f} % of {o.sum()} '
          f'(longest {longest / fps:.2f} s); model {np.median(tms) if tms else float("nan"):.3f} ms median, {np.max(tms) if tms else float("nan"):.3f} max')

if __name__ == '__main__':
    main()
