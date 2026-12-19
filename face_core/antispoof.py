"""Passive anti-spoofing: is this a real face, or a photo / phone screen / print?

Uses two small MiniFASNet models from Silent-Face-Anti-Spoofing (Apache-2.0,
ONNX weights from github.com/yakhyo/face-anti-spoofing). They look at texture
cues a single camera frame carries (print grain, screen moire and glare, the
flat edges of a photo or phone) and need no movement from the user.

Two models see the face at different zoom levels (2.7x and 4.0x the face box,
so the second also sees the edges of a phone or paper held up). Their
"real" probabilities are averaged.

Honest limit: on a plain RGB webcam this stops photos and phone/tablet screens
well, but not a good 3D mask or a high-quality replay on a large monitor.
The head-turn mode is stronger.
"""
from __future__ import annotations

import cv2
import numpy as np

from . import config

# (model file, crop scale around the face box)
_MODELS = ((config.ANTISPOOF_V2_MODEL, 2.7), (config.ANTISPOOF_V1SE_MODEL, 4.0))
_INPUT = 80          # both models take 80x80 BGR, raw 0-255 values
_REAL = 1            # output classes: 0 = print, 1 = real, 2 = screen/replay


def _crop(frame: np.ndarray, box, scale: float) -> np.ndarray:
    h, w = frame.shape[:2]
    x, y, bw, bh = box
    scale = min((h - 1) / bh, (w - 1) / bw, scale)
    nw, nh = bw * scale, bh * scale
    cx, cy = x + bw / 2, y + bh / 2
    x1, y1 = max(0, int(cx - nw / 2)), max(0, int(cy - nh / 2))
    x2, y2 = min(w - 1, int(cx + nw / 2)), min(h - 1, int(cy + nh / 2))
    return cv2.resize(frame[y1:y2 + 1, x1:x2 + 1], (_INPUT, _INPUT))


class AntiSpoof:
    def __init__(self) -> None:
        self.nets = []
        for path, scale in _MODELS:
            if not path.exists():
                raise FileNotFoundError(f"Model missing: {path}")
            self.nets.append((cv2.dnn.readNetFromONNX(str(path)), scale))

    def real_score(self, frame: np.ndarray, box) -> float:
        """Probability (0..1) that this face is a real, live person in front of the camera."""
        probs = []
        for net, scale in self.nets:
            blob = _crop(frame, box, scale).astype(np.float32).transpose(2, 0, 1)[None]
            net.setInput(blob)
            logits = net.forward().reshape(-1).astype(np.float64)
            e = np.exp(logits - logits.max())
            probs.append(e / e.sum())
        return float(np.mean(probs, axis=0)[_REAL])
