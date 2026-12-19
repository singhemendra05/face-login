"""Runs (hidden, as you) each time you sign in. If a Windows upgrade removed Face Login,
it starts the installer in restore mode: one administrator "Yes" and it is back,
with your face, password and settings. If Face Login is installed, it does nothing.

Started from HKCU\\...\\Run, which lives in your own profile and survives upgrades.
"""
import ctypes
import os
import time
import winreg
from pathlib import Path

CLSID = "{7E773AB7-4AF8-4FCF-B1CD-60E926AF39AD}"
PACKAGE = Path(__file__).resolve().parent.parent          # ...\FaceLogin\package
INSTALLER = PACKAGE / "install.ps1"
LOG = Path(os.environ.get("LOCALAPPDATA", Path.home())) / "FaceLogin" / "repair.log"


def log(msg: str) -> None:
    try:
        with LOG.open("a", encoding="utf-8") as f:
            f.write(f"{time.strftime('%Y-%m-%d %H:%M:%S')} {msg}\n")
    except OSError:
        pass


def _default(root, path):
    try:
        with winreg.OpenKey(root, path) as k:
            return winreg.QueryValueEx(k, "")[0]
    except OSError:
        return None


def installed() -> bool:
    tile = rf"SOFTWARE\Microsoft\Windows\CurrentVersion\Authentication\Credential Providers\{CLSID}"
    try:
        winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, tile).Close()
    except OSError:
        return False
    dll = _default(winreg.HKEY_LOCAL_MACHINE, rf"SOFTWARE\Classes\CLSID\{CLSID}\InprocServer32")
    return bool(dll) and Path(dll).exists()


def main() -> None:
    if installed() or not INSTALLER.exists():
        return
    time.sleep(10)              # let the desktop finish loading first
    if installed():
        return
    log("Face Login missing (Windows update?) - asking to restore")
    args = f'-NoProfile -ExecutionPolicy Bypass -File "{INSTALLER}" -Restore'
    rc = ctypes.windll.shell32.ShellExecuteW(None, "runas", "powershell.exe", args, str(PACKAGE), 1)
    log(f"restore started rc={rc}" if rc > 32 else f"restore not started (declined?) rc={rc}")


if __name__ == "__main__":
    main()
