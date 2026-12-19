import os

# Hide OpenCV's harmless backend warnings.
os.environ.setdefault("OPENCV_LOG_LEVEL", "ERROR")
