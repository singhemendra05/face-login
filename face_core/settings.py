"""User-chosen options, stored in HKLM\\SOFTWARE\\FaceLogin (only admins can change them)."""
import winreg

REG_KEY = r"SOFTWARE\FaceLogin"


def _get(name, default):
    try:
        with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, REG_KEY) as k:
            return winreg.QueryValueEx(k, name)[0]
    except OSError:
        return default


def quick_mode() -> bool:
    """True = sign in as soon as the face is recognised (no head turn). Default: off."""
    return _get("QuickMode", 0) == 1
