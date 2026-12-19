"""Liveness: prove the face is a real 3D head, not a photo.

The user turns their head slightly to either side and back. On a real head the
nose tip moves sideways relative to the eyes (it sticks out in 3D), so

    yaw_ratio = (nose offset from eye midpoint, along the eye line) / eye distance

swings by ~0.15-0.25 for a 20-30 degree turn. A flat photo that is tilted or
turned keeps the same proportions (the nose is printed on the same plane as
the eyes), so the ratio barely moves. Identity is checked before AND after the
turn, and the face must be tracked continuously the whole time, so someone
can't swap faces mid-check.

Limit (stated honestly in the README): a replayed video of the user turning
their head could still pass. This is a convenience login, not bank security.
"""
from __future__ import annotations

import time
from dataclasses import dataclass, field
from enum import Enum

import numpy as np

from . import config
from .engine import Face


def yaw_ratio(face: Face) -> float:
    right_eye, left_eye, nose = face.landmarks[0], face.landmarks[1], face.landmarks[2]
    d = left_eye - right_eye
    dist = float(np.linalg.norm(d))
    if dist < 1e-3:
        return 0.0
    mid = (left_eye + right_eye) / 2
    return float(np.dot(nose - mid, d / dist) / dist)


class Stage(Enum):
    FIND = "find"          # recognise the user, facing the camera
    TURN = "turn"          # turn head to one side
    BACK = "back"          # face the camera again, recognised again
    DONE = "done"
    FAILED = "failed"


PROMPTS = {
    Stage.FIND: "Look at the camera",
    Stage.TURN: "Slowly turn your head a little to the side",
    Stage.BACK: "Now look back at the camera",
    Stage.DONE: "Recognised",
}


@dataclass
class LivenessCheck:
    """Feed it one frame result at a time; it walks FIND -> TURN -> BACK -> DONE."""
    stage: Stage = Stage.FIND
    baseline: float = 0.0
    streak: int = 0
    max_swing: float = 0.0
    _ratios: list = field(default_factory=list)
    _last_box: tuple | None = None
    _last_seen: float = 0.0
    _stage_start: float = field(default_factory=time.time)
    fail_reason: str = ""

    @property
    def prompt(self) -> str:
        return PROMPTS.get(self.stage, self.fail_reason)

    def _reset(self, why: str = "") -> None:
        self.stage, self.streak, self._ratios, self.max_swing = Stage.FIND, 0, [], 0.0
        self._stage_start = time.time()
        self.fail_reason = why

    def _go(self, stage: Stage) -> None:
        self.stage, self.streak = stage, 0
        self._stage_start = time.time()

    def _tracked(self, face: Face, now: float) -> bool:
        """Same face as last frame? (no big jump, not lost for long)"""
        ok = True
        if self._last_box is not None:
            x, y, w, h = face.box
            px, py, pw, ph = self._last_box
            jump = np.hypot((x + w / 2) - (px + pw / 2), (y + h / 2) - (py + ph / 2))
            ok = jump < 0.5 * max(pw, w) and now - self._last_seen < config.TRACK_LOST_S
        self._last_box, self._last_seen = face.box, now
        return ok

    def update(self, face: Face | None, score: float | None) -> Stage:
        """score = identity similarity for this frame (None if frame unusable)."""
        now = time.time()
        if self.stage in (Stage.DONE, Stage.FAILED):
            return self.stage

        if face is None:
            if self.stage != Stage.FIND and now - self._last_seen > config.TRACK_LOST_S:
                self._reset("Face lost - start again")
            return self.stage

        if not self._tracked(face, now) and self.stage != Stage.FIND:
            self._reset("Face changed - start again")
            return self.stage

        if self.stage != Stage.FIND and now - self._stage_start > config.LIVENESS_STEP_TIMEOUT_S:
            self._reset("Too slow - start again")
            return self.stage

        r = yaw_ratio(face)
        matched = score is not None and score >= config.MATCH_THRESHOLD

        if self.stage == Stage.FIND:
            frontal = abs(r) < config.FRONTAL_MAX
            if matched and frontal:
                self.streak += 1
                self._ratios.append(r)
                if self.streak >= config.MATCH_FRAMES_NEEDED:
                    self.baseline = float(np.median(self._ratios))
                    self._go(Stage.TURN)
            else:
                self.streak, self._ratios = 0, []

        elif self.stage == Stage.TURN:
            swing = abs(r - self.baseline)
            self.max_swing = max(self.max_swing, swing)
            if swing >= config.TURN_DELTA:
                self._go(Stage.BACK)

        elif self.stage == Stage.BACK:
            if matched and abs(r - self.baseline) < config.RETURN_DELTA:
                self.streak += 1
                if self.streak >= 2:
                    self._go(Stage.DONE)
            else:
                self.streak = 0

        return self.stage
