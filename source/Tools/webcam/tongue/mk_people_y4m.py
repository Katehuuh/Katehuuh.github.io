"""The page check's camera clip: photos of people who are in no training and whose answer is a middling one (the untouched test's, once it was spent: final_test.npz), so that a wrong
picture shows in the number. Each face fills the middle square of a 640 x 480 frame, 2 s a person at 30 fps -> tmp/people.y4m and tmp/people.npz (the frames as the camera gives them, landmarks
as the page's tracker settles on them: 24 passes; logits; lm2: the mirrored frames'), in the work folder only: photos of real people, never to be published. CPU, about 1 GB, 3 minutes. python -I mk_people_y4m.py <folder with TongueNet.onnx, TongueNet.q8> [people]"""
import sys as _s, pathlib as _p; _s.path.insert(0, str(_p.Path(__file__).resolve().parent)); from paths import *
import sys, numpy as np, cv2
from geom import unit, EA, EB, LIP0, LIP1
from page_net import Net, by_map, map_of, camera_picture
n = int(sys.argv[2]) if len(sys.argv) > 2 else 14; net = Net(sys.argv[1]); sys.argv = sys.argv[:1] + ['0', '1']
from pool_faces import faces, head, warp, points_tf      # (Epic's detector and head network on the CPU; its worker runs only as the main script)
def settled(img):
    """the largest face's landmarks when the head network's own landmarks have been its next crop 24 times, as on the page while a picture stands still (after the two passes of the pool they still move, by 3 % or 4 degrees on some)"""
    F = [l for l, _ in faces(img)]; lm = max(F, key=unit) if F else None
    for _ in range(24 if F else 0): m = points_tf(lm, 256, 256); l = (head.run(['landmarks'], {'input': warp(img, m, 256, False)})[0][0].astype(np.float64) + 0.5) * 256; lm = l @ np.array([[m[0], m[3]], [m[1], m[4]]]) + np.array([m[2], m[5]])
    return lm
d = np.load(WORK / 'final_test.npz'); z = d['z m39']; K, ID = d['key'].tolist(), d['id'].tolist(); parts = {}; C = []
for i in np.argsort(np.abs(z)):
    if abs(z[i]) > 3.2 or len(C) >= 3 * n: break
    part, at = K[i].split(':'); com = part == 'c'; f = (WORK / 'commons' / 'faces' / 'c.npz') if com else (WORK / 'pool' / 'faces' / f'{part}.npz')
    if f not in parts: parts[f] = np.load(f)['lm']
    lm = parts[f][int(at)].astype(float); a, b, c = lm[EA - 835], lm[EB - 835], lm[LIP0 - 835:LIP1 - 835].mean(0); u = max(np.hypot(*(b - a)), 1.35 * np.hypot(*((a + b) / 2 - c)))
    p = next(iter((WORK / 'commons' / 'img').rglob(f'{ID[i]}.*')), None) if com else WORK / 'pool' / 'img' / ID[i][:2] / f'{ID[i]}.jpg'
    im = cv2.imdecode(np.fromfile(p, np.uint8), cv2.IMREAD_COLOR) if p and p.exists() else None
    if im is None: continue
    if com and max(im.shape[:2]) > 1600: k = 1600 / max(im.shape[:2]); im = cv2.resize(im, None, fx=k, fy=k, interpolation=cv2.INTER_AREA)      # (as faces_dir.py read them)
    # a window of 3.4 face sizes round the face, 480 pixels (black outside the photo), then the way through the camera: 4:2:0
    m = ((a + b) / 2 + c) / 2; s = 3.4 * u / 480; A = np.array([[s, 0, m[0] - 240 * s], [0, s, m[1] - 240 * s]])
    if s > 1.2: im = cv2.GaussianBlur(im, (0, 0), 0.45 * s)
    frame = np.full((480, 640, 3), 90, np.uint8); frame[:, 80:560] = cv2.warpAffine(im, A, (480, 480), flags=cv2.INTER_LINEAR | cv2.WARP_INVERSE_MAP)
    raw = cv2.cvtColor(frame, cv2.COLOR_BGR2YUV_I420); rgb = camera_picture(raw); l = settled(rgb)
    if l is not None: C.append(dict(raw=raw, rgb=rgb, lm=l, z=net(by_map(rgb, map_of(l))), y=int(d['y'][i]), key=K[i]))
S = []      # spread over the middle: the candidates nearest to n logits from -2.5 to 2.5
for t in np.linspace(-2.5, 2.5, min(n, len(C))): S.append(min((c for c in C if all(c is not s for s in S)), key=lambda c: abs(c['z'] - t)))
S = [S[i] for i in np.random.default_rng(5).permutation(len(S))]
for x in S: l = settled(np.ascontiguousarray(x['rgb'][:, ::-1])); x['lm2'] = x['lm'] * np.nan if l is None else l
with open(WORK / 'tmp' / 'people.y4m', 'wb') as f:
    f.write(b'YUV4MPEG2 W640 H480 F30:1 Ip A1:1 C420jpeg\n')
    for x in S: f.write((b'FRAME\n' + x['raw'].tobytes()) * 60)
np.savez(WORK / 'tmp' / 'people.npz', **{k: np.array([x[k] for x in S]) for k in ('rgb', 'lm', 'lm2', 'z', 'y', 'key')})
print(len(C), 'candidates;', len(S), 'people, logits', np.round([x['z'] for x in S], 2).tolist(), 'labels', [x['y'] for x in S], 'face sizes', [int(unit(x['lm'])) for x in S])
