"""Helper the login-screen tile launches (as SYSTEM, no window).

Talks to the tile over stdout, one line at a time:
    STATUS:<text>         -> shown under "Face Login" on the tile
    RESULT:OK             -> face + liveness passed
    RESULT:FAIL:<code>    -> anything else (tile keeps the password option as normal)

    READY                  -> everything is loaded (only the camera is still off)

    facecheck.py           full check
    facecheck.py --wait    load everything, then wait for a "GO" line on stdin before
                           turning the camera on (the tile starts it while the lock screen is up)
    facecheck.py --probe   only check the camera can be opened (used by the installer)
"""
import os
import sys
import threading
import time
from pathlib import Path

# Installed copy reads the locked-down profile in ProgramData.
os.environ.setdefault("FACELOGIN_DATA_DIR",
                      str(Path(os.environ.get("ProgramData", r"C:\ProgramData")) / "FaceLogin"))

from face_core import config  # noqa: E402
from face_core.check import OK, run_check  # noqa: E402

LOG = config.DATA_DIR / "facelogin.log"


def log(msg: str) -> None:
    try:
        if LOG.exists() and LOG.stat().st_size > 256_000:
            LOG.replace(LOG.with_suffix(".old.log"))
        with LOG.open("a", encoding="utf-8") as f:
            f.write(f"{time.strftime('%Y-%m-%d %H:%M:%S')} {msg}\n")
    except OSError:
        pass


def emit(line: str) -> None:
    sys.stdout.write(line + "\n")
    sys.stdout.flush()


def wait_for_go(signal: threading.Event) -> None:
    """Tile writes "GO" on stdin when the user wants to sign in. Anything else
    (stdin closed = the tile went away) ends this helper without touching the camera."""
    try:
        line = sys.stdin.readline()
    except (OSError, ValueError):
        line = ""
    if line.strip() == "GO":
        signal.set()
    else:
        os._exit(0)


def main() -> int:
    if "--probe" in sys.argv:
        from face_core.engine import open_camera
        try:
            cap = open_camera()
            ok = all(cap.read()[0] for _ in range(5))
            cap.release()
        except RuntimeError:
            ok = False
        emit("RESULT:OK" if ok else "RESULT:FAIL:camera")
        log(f"probe camera ok={ok}")
        return 0 if ok else 3

    timeout = config.VERIFY_TIMEOUT_S
    for a in sys.argv[1:]:
        if a.startswith("--timeout="):
            timeout = float(a.split("=", 1)[1])

    start_signal = None
    if "--wait" in sys.argv:
        # Started early by the tile (lock screen up): load everything now, keep the camera
        # OFF, and turn it on only when the tile sends "GO" (the user pressed a key).
        start_signal = threading.Event()
        threading.Thread(target=wait_for_go, args=(start_signal,), daemon=True).start()
    else:
        emit("STATUS:Starting camera...")
    try:
        from face_core.settings import quick_mode
        code = run_check(on_status=lambda m: emit("STATUS:" + m), timeout=timeout,
                         liveness=not quick_mode(), start_signal=start_signal,
                         on_ready=lambda: emit("READY"), on_success=lambda: emit("RESULT:OK"))
    except Exception as e:  # never leave the tile hanging
        log(f"error {type(e).__name__}: {e}")
        emit("RESULT:FAIL:error")
        return 5
    log(f"check result={code}")
    if code != OK:          # OK was already sent the moment the face passed
        emit(f"RESULT:FAIL:{code}")
    return code


if __name__ == "__main__":
    sys.exit(main())
