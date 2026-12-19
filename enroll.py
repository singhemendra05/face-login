"""Enroll your face: captures ~20 samples from different angles.

    python enroll.py          # new profile (replaces any old one)
    python enroll.py --add    # add samples, e.g. in different lighting / with glasses
    python enroll.py --delete # remove your face profile
"""
import argparse
import sys
import time

import cv2
import numpy as np

from face_core import config, profile_store, ui
from face_core.engine import FaceEngine, open_camera

POSES = ["Look straight at the camera", "Turn your head slightly LEFT",
         "Turn your head slightly RIGHT", "Tilt your head slightly UP",
         "Tilt your head slightly DOWN"]
SAME_PERSON_MIN = 0.50   # every sample must look like the others (no second person sneaking in)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--add", action="store_true", help="add to the existing profile")
    ap.add_argument("--delete", action="store_true", help="delete the face profile")
    args = ap.parse_args()

    if args.delete:
        print("Face profile deleted." if profile_store.delete() else "No face profile found.")
        return 0

    existing = profile_store.load() if args.add else None
    if args.add and existing is None:
        print("No existing profile to add to - run enroll.py without --add first.")
        return 2

    engine = FaceEngine()
    try:
        cap = open_camera()
    except RuntimeError as e:
        print(e)
        return 3

    total = config.ENROLL_SAMPLES
    per_pose = max(1, total // len(POSES))
    samples: list[np.ndarray] = []
    last = 0.0
    win = "Face Login - Enroll  (Esc to cancel)"
    try:
        while len(samples) < total:
            ok, frame = cap.read()
            if not ok:
                print("Camera stopped sending frames.")
                return 3
            pose = POSES[min(len(samples) // per_pose, len(POSES) - 1)]
            view = frame.copy()
            ui.banner(view, pose, ui.WHITE, 0)

            face = engine.detect(frame)
            if face is None:
                ui.banner(view, "No face found", ui.RED, 1)
            else:
                good, why = engine.quality_ok(frame, face)
                if not good:
                    ui.draw_face(view, face, ui.YELLOW)
                    ui.banner(view, why, ui.YELLOW, 1)
                elif time.time() - last >= config.ENROLL_MIN_GAP_S:
                    emb = engine.embed(frame, face)
                    ref = samples if samples else (list(existing) if existing is not None else [])
                    if ref and float(np.mean(np.array(ref) @ emb)) < SAME_PERSON_MIN:
                        ui.draw_face(view, face, ui.RED)
                        ui.banner(view, "Different face? Only one person please", ui.RED, 1)
                    else:
                        samples.append(emb)
                        last = time.time()
                        ui.draw_face(view, face, ui.GREEN)
                else:
                    ui.draw_face(view, face, ui.GREEN)

            ui.progress(view, len(samples), total)
            cv2.imshow(win, view)
            if cv2.waitKey(1) & 0xFF == 27:
                print("Cancelled - nothing saved.")
                return 1
    finally:
        cap.release()
        cv2.destroyAllWindows()

    new = np.array(samples)
    if existing is not None:
        new = np.vstack([existing, new])
    profile_store.save(new)
    print(f"Enrolled: {len(new)} face samples saved to {config.ENROLL_FILE}")
    print("Only numeric face fingerprints were saved - no photos.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
