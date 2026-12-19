"""Small drawing helpers for the preview windows."""
import cv2

GREEN = (80, 200, 80)
RED = (60, 60, 230)
YELLOW = (40, 200, 230)
WHITE = (255, 255, 255)


def banner(frame, text, color=WHITE, line=0):
    y = 30 + line * 30
    cv2.rectangle(frame, (0, y - 24), (frame.shape[1], y + 8), (0, 0, 0), -1)
    cv2.putText(frame, text, (10, y), cv2.FONT_HERSHEY_SIMPLEX, 0.7, color, 2, cv2.LINE_AA)


def draw_face(frame, face, color):
    x, y, w, h = face.box
    cv2.rectangle(frame, (x, y), (x + w, y + h), color, 2)
    for px, py in face.landmarks.astype(int):
        cv2.circle(frame, (int(px), int(py)), 2, color, -1)


def progress(frame, done, total):
    w = frame.shape[1]
    y = frame.shape[0] - 12
    cv2.rectangle(frame, (10, y - 8), (w - 10, y + 4), (60, 60, 60), -1)
    cv2.rectangle(frame, (10, y - 8), (10 + int((w - 20) * done / total), y + 4), GREEN, -1)
