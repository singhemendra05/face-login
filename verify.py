"""Test the face check in a window (recognition + liveness).

    python verify.py                 # full check: look, turn head slightly, look back
    python verify.py --no-liveness   # recognition only (testing)

Exit codes: 0 = match, 1 = no match / timeout, 2 = no profile, 3 = camera error, 4 = cancelled.
"""
import argparse
import sys

from face_core import config
from face_core.check import OK, run_check

if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--no-liveness", action="store_true")
    ap.add_argument("--headless", action="store_true")
    ap.add_argument("--timeout", type=float, default=config.VERIFY_TIMEOUT_S)
    a = ap.parse_args()
    code = run_check(on_status=lambda m: print("  ", m), show_window=not a.headless,
                     timeout=a.timeout, liveness=not a.no_liveness)
    print("MATCH" if code == OK else "NO MATCH")
    sys.exit(code)
