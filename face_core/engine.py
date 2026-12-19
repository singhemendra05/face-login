"""Face detection (YuNet) + recognition (SFace) on top of OpenCV."""
from __future__ import annotations

from dataclasses import dataclass

import cv2
import numpy as np

from . import config

try:
    cv2.utils.logging.setLogLevel(cv2.utils.logging.LOG_LEVEL_ERROR)
except AttributeError:
    pass


@dataclass
class Face:
    box: tuple[int, int, int, int]   # x, y, w, h
    score: float
    row: np.ndarray                  # raw YuNet row (box + 5 landmarks + score)
    landmarks: np.ndarray            # 5x2: right eye, left eye, nose, mouth R, mouth L


class FaceEngine:
    def __init__(self) -> None:
        for m in (config.DETECTOR_MODEL, config.RECOGNIZER_MODEL):
            if not m.exists():
                raise FileNotFoundError(f"Model missing: {m}")
        self.detector = cv2.FaceDetectorYN.create(
            str(config.DETECTOR_MODEL), "", (320, 320),
            config.DETECT_SCORE, 0.3, 5000)
        self.recognizer = cv2.FaceRecognizerSF.create(str(config.RECOGNIZER_MODEL), "")
        self._size = (0, 0)

    def detect(self, frame: np.ndarray) -> Face | None:
        """Return the largest confident face in the frame, or None."""
        h, w = frame.shape[:2]
        if (w, h) != self._size:
            self.detector.setInputSize((w, h))
            self._size = (w, h)
        _, faces = self.detector.detect(frame)
        if faces is None or len(faces) == 0:
            return None
        row = max(faces, key=lambda f: f[2] * f[3])
        x, y, bw, bh = (int(v) for v in row[:4])
        return Face((x, y, bw, bh), float(row[-1]), row,
                    row[4:14].reshape(5, 2).copy())

    def quality_ok(self, frame: np.ndarray, face: Face) -> tuple[bool, str]:
        x, y, w, h = face.box
        if w < config.MIN_FACE_PX:
            return False, "Move closer"
        fh, fw = frame.shape[:2]
        if x < 0 or y < 0 or x + w > fw or y + h > fh:
            return False, "Centre your face"
        crop = cv2.cvtColor(frame[y:y + h, x:x + w], cv2.COLOR_BGR2GRAY)
        if cv2.Laplacian(crop, cv2.CV_64F).var() < config.MIN_SHARPNESS:
            return False, "Hold still / more light"
        return True, ""

    def embed(self, frame: np.ndarray, face: Face) -> np.ndarray:
        """128-d L2-normalised face embedding (numbers only, not a picture)."""
        aligned = self.recognizer.alignCrop(frame, face.row)
        feat = self.recognizer.feature(aligned).flatten().astype(np.float32)
        return feat / (np.linalg.norm(feat) + 1e-9)

    @staticmethod
    def similarity(emb: np.ndarray, profile: np.ndarray) -> float:
        """Mean of the top-3 cosine similarities against the enrolled samples."""
        sims = profile @ emb
        k = min(3, len(sims))
        return float(np.sort(sims)[-k:].mean())


def open_camera(index: int = config.CAMERA_INDEX) -> cv2.VideoCapture:
    # DirectShow opens much faster than the default backend on most laptops.
    # The size is passed while opening: setting it afterwards restarts the camera (~0.45 s).
    size = [cv2.CAP_PROP_FRAME_WIDTH, 640, cv2.CAP_PROP_FRAME_HEIGHT, 480]
    cap = cv2.VideoCapture(index, cv2.CAP_DSHOW, size)
    if not cap.isOpened():
        cap = cv2.VideoCapture(index, cv2.CAP_ANY, size)
    if not cap.isOpened():
        raise RuntimeError("Camera unavailable")
    return cap
