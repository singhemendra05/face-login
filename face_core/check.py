"""One full face check: recognise the user + liveness, with live status updates."""
from __future__ import annotations

import threading
import time
from collections import deque
from typing import Callable

import cv2

from . import config, profile_store, ui
from .antispoof import AntiSpoof
from .engine import FaceEngine, open_camera
from .liveness import LivenessCheck, Stage

# Result codes (also used as process exit codes)
OK, NO_MATCH, NO_PROFILE, CAMERA_ERROR, CANCELLED = 0, 1, 2, 3, 4


class _CameraOpener:
    """Turns the camera on in a background thread, so it warms up while the models load.

    With a start signal (the sign-in tile's "GO"), the camera stays OFF until it is set.
    """

    def __init__(self, start_signal: threading.Event | None = None) -> None:
        self.cap = None
        self._signal = start_signal
        self._thread = threading.Thread(target=self._run, daemon=True)
        self._thread.start()

    def _run(self) -> None:
        if self._signal is not None:
            self._signal.wait()
        try:
            self.cap = open_camera()
        except RuntimeError:
            self.cap = None

    def get(self):
        self._thread.join()
        return self.cap

    def discard(self) -> None:
        """Make sure the camera ends up off if we stop early."""
        if self._signal is None or self._signal.is_set():
            cap = self.get()
            if cap is not None:
                cap.release()


def run_check(on_status: Callable[[str], None] = print,
              show_window: bool = False,
              timeout: float = config.VERIFY_TIMEOUT_S,
              liveness: bool = True,
              start_signal: threading.Event | None = None,
              on_ready: Callable[[], None] | None = None,
              on_success: Callable[[], None] | None = None) -> int:
    """start_signal: wait for it before turning the camera on (the models load meanwhile).
    on_ready: called once everything except the camera is loaded.
    on_success: called the moment the face passes, before the camera is switched off
    (switching it off takes ~0.3 s; the sign-in shouldn't wait for that)."""
    profile = profile_store.load()
    if profile is None:
        on_status("No face enrolled")
        return NO_PROFILE

    opener = _CameraOpener(start_signal)
    try:
        engine = FaceEngine()
        spoof = None if liveness else AntiSpoof()   # quick mode never runs without the photo check
    except BaseException:
        opener.discard()
        raise
    recent = deque(maxlen=config.QUICK_WINDOW_FRAMES)   # quick mode: pass/fail of the last few frames
    if on_ready is not None:
        on_ready()
    if start_signal is not None and not start_signal.is_set():
        start_signal.wait()
        on_status("Starting camera...")
    cap = opener.get()
    if cap is None:
        on_status("Camera unavailable")
        return CAMERA_ERROR

    live = LivenessCheck()
    last_msg = ""
    start = time.time()
    win = "Face Login - Verify  (Esc to cancel)"

    def say(msg: str) -> None:
        nonlocal last_msg
        if msg != last_msg:
            last_msg = msg
            on_status(msg)

    try:
        while time.time() - start < timeout:
            ok, frame = cap.read()
            if not ok:
                say("Camera unavailable")
                return CAMERA_ERROR

            face = engine.detect(frame)
            score = None
            real = 0.0
            hint = ""
            if face is not None:
                good, why = engine.quality_ok(frame, face)
                if good:
                    score = engine.similarity(engine.embed(frame, face), profile)
                elif live.stage == Stage.FIND:
                    hint = why        # only nag about quality while still identifying

            if liveness:
                stage = live.update(face, score)
            else:   # quick mode: no head turn; every frame must match AND look like a real face
                real = spoof.real_score(frame, face.box) if score is not None else 0.0
                matched = (score or -1) >= config.MATCH_THRESHOLD
                if matched and real < config.REAL_THRESHOLD:
                    hint = "Photo or screen detected"
                recent.append(matched and real >= config.REAL_THRESHOLD)
                live.streak = sum(recent)       # one noisy webcam frame no longer restarts the count
                stage = Stage.DONE if live.streak >= config.QUICK_MATCH_FRAMES else Stage.FIND

            if stage == Stage.DONE:
                say("Recognised")
                if on_success is not None:
                    on_success()
                return OK

            if hint:
                say(hint)
            elif live.fail_reason and live.stage == Stage.FIND and face is None:
                say(live.fail_reason)
            else:
                say(live.prompt if face is not None else "Looking for your face...")

            if show_window:
                view = frame.copy()
                color = ui.GREEN if (score or -1) >= config.MATCH_THRESHOLD else ui.YELLOW
                if face is not None:
                    ui.draw_face(view, face, color)
                ui.banner(view, last_msg, color, 0)
                if score is not None:
                    ui.banner(view, f"match {score:.2f}   stage {live.stage.value}" +
                              (f"   real {real:.2f}" if not liveness else ""), ui.WHITE, 1)
                cv2.imshow(win, view)
                if cv2.waitKey(1) & 0xFF == 27:
                    return CANCELLED
    finally:
        cap.release()
        if show_window:
            cv2.destroyAllWindows()

    say("Not recognised")
    return NO_MATCH
