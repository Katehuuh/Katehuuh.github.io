"""mouth_data.py on still photos (a folder of .jpg): each photo as a camera frame (the detector, then the head network twice, the second
from the first's landmarks, as a tracked face is cropped), its mouth picture; one npz for the folder, with the file names (files).
  python -I Tools/webcam/photos_data.py <Content/MwhWebcam> <folder> <out.npz>   (Docs/CYCLE6.md, Webcam tongue and lips)"""
import sys
from pathlib import Path
import numpy as np
import onnxruntime as ort
from PIL import Image
sys.path.insert(0, str(Path(__file__).resolve().parent))
from face_offline import bbox_tf, points_tf, warp, nms
from mouth_data import crop, mouth_map, EYE_A, EYE_B

def main():
    models, folder, out = sys.argv[1], Path(sys.argv[2]), sys.argv[3]
    so = ort.SessionOptions(); so.log_severity_level = 3; so.intra_op_num_threads = 6
    det = ort.InferenceSession(models + '/FaceDetector.onnx', so, providers=['CPUExecutionProvider'])
    head = ort.InferenceSession(models + '/HeadPoseTracker.onnx', so, providers=['CPUExecutionProvider'])
    LM, EY, CR, BG, FN = [], [], [], [], []
    for f in sorted(folder.glob('*.jpg')):
        try: img = np.asarray(Image.open(f).convert('RGB'))
        except Exception: continue
        h, w = img.shape[:2]
        o = det.run(None, {'input': warp(img, bbox_tf([0, 0, 1, 1], w, h, 300, 'detector'), 300, 300, True)})
        d = dict(zip([x.name for x in det.get_outputs()], o))
        faces = nms(d['output'][0], d['865'][0])
        lm = None
        if faces:
            s, x1, y1, x2, y2 = max(faces, key=lambda t: (t[3] - t[1]) * (t[4] - t[2])); y1 -= 0.33 * (y2 - y1)
            m = bbox_tf([x1, y1, x2, y2], w, h, 256, 'sparse')
            for _ in range(2):
                r = head.run(['landmarks', 'score'], {'input': warp(img, m, 256, 256, False)})
                sc = float(np.ravel(r[1])[0]); l = r[0][0].astype(np.float64)
                if sc <= 0.5: lm = None; break
                px, py = (l[:, 0] + 0.5) * 256, (l[:, 1] + 0.5) * 256
                lm = np.stack([m[0] * px + m[1] * py + m[2], m[3] * px + m[4] * py + m[5]], 1)
                m = points_tf(lm, 256, 256)
        if lm is None:
            LM.append(np.full((1573, 2), np.nan, np.float32)); EY.append(0.0)
            CR.append(np.zeros((48, 48, 3), np.uint8)); BG.append(np.zeros((96, 96, 3), np.uint8))
        else:
            LM.append(lm.astype(np.float32)); EY.append(float(np.hypot(*(lm[EYE_A] - lm[EYE_B]))))
            CR.append(crop(img, mouth_map(lm), 48)); BG.append(crop(img, mouth_map(lm, 96), 96))
        FN.append(f.name)
    np.savez_compressed(out, lm=np.array(LM), eye=np.array(EY, np.float32), crop=np.array(CR), big=np.array(BG), files=np.array(FN),
                        frame=np.arange(len(FN)), score=np.array(EY) > 0, size=np.array([0, 0]))
    print(out, 'photos', len(FN), 'faces', int((np.array(EY) > 0).sum()))

if __name__ == '__main__':
    main()
