"""Save / load the enrolled face profile (embeddings only, never images)."""
from __future__ import annotations

import time

import numpy as np

from . import config


def save(embeddings: np.ndarray) -> None:
    config.DATA_DIR.mkdir(parents=True, exist_ok=True)
    tmp = config.ENROLL_FILE.with_suffix(".tmp.npz")
    np.savez(tmp, embeddings=embeddings.astype(np.float32), created=time.time())
    tmp.replace(config.ENROLL_FILE)


def load() -> np.ndarray | None:
    if not config.ENROLL_FILE.exists():
        return None
    with np.load(config.ENROLL_FILE) as data:
        return data["embeddings"]


def delete() -> bool:
    if config.ENROLL_FILE.exists():
        config.ENROLL_FILE.unlink()
        return True
    return False
