"""Shared settings for the face core."""
import os
from pathlib import Path

PROJECT_DIR = Path(__file__).resolve().parent.parent
MODELS_DIR = PROJECT_DIR / "models"
DETECTOR_MODEL = MODELS_DIR / "face_detection_yunet_2023mar.onnx"
RECOGNIZER_MODEL = MODELS_DIR / "face_recognition_sface_2021dec.onnx"

# Face data lives outside the (OneDrive-synced) project folder so it never
# leaves this PC. Phase 3 moves it to a locked-down ProgramData folder.
#   - dev/testing:          %LOCALAPPDATA%\FaceLogin
#   - installed (login):    %ProgramData%\FaceLogin (SYSTEM + Administrators only),
#                           selected by the FACELOGIN_DATA_DIR environment variable
DATA_DIR = Path(os.environ.get("FACELOGIN_DATA_DIR")
                or Path(os.environ.get("LOCALAPPDATA", Path.home())) / "FaceLogin")
ENROLL_FILE = DATA_DIR / "face_profile.npz"

CAMERA_INDEX = 0

# Detection
DETECT_SCORE = 0.80          # YuNet confidence needed to accept a face (identity is checked separately)
MIN_FACE_PX = 90             # face box must be at least this wide (too far = unreliable)
MIN_SHARPNESS = 40.0         # Laplacian variance; lower = blurry frame, skipped

# Recognition (SFace cosine similarity; OpenCV's suggested cut-off is 0.363,
# we are stricter because a false accept is worse than a retry)
MATCH_THRESHOLD = 0.45
MATCH_FRAMES_NEEDED = 3      # consecutive matching frames before we say "match"
QUICK_MATCH_FRAMES = 5       # quick mode (no head turn): this many passing frames...
QUICK_WINDOW_FRAMES = 7      # ...out of the last this many (so one noisy frame doesn't restart it)

# Enrollment
ENROLL_SAMPLES = 20
ENROLL_MIN_GAP_S = 0.25      # time between captured samples, so poses differ

VERIFY_TIMEOUT_S = 30

# Liveness (see liveness.py)
FRONTAL_MAX = 0.10           # |yaw ratio| counted as "facing the camera"
TURN_DELTA = 0.12            # swing needed to prove a 3D head (~17 degree turn)
RETURN_DELTA = 0.06          # back to within this of the starting pose
LIVENESS_STEP_TIMEOUT_S = 8  # each step must finish within this
TRACK_LOST_S = 0.6           # face may vanish this long before we restart

# Passive anti-spoofing for Quick mode (see antispoof.py)
ANTISPOOF_V2_MODEL = MODELS_DIR / "MiniFASNetV2.onnx"
ANTISPOOF_V1SE_MODEL = MODELS_DIR / "MiniFASNetV1SE.onnx"
REAL_THRESHOLD = 0.80        # each frame must look at least this "real" (strict: photos score far lower)
