"""Keep Face Login alive across big Windows upgrades.

A feature upgrade can wipe Program Files\\FaceLogin, ProgramData\\FaceLogin and the
sign-in registration, but it keeps the user's own profile folder. So a copy of
everything needed lives in %LOCALAPPDATA%\\FaceLogin:

    package\\   the installer package (Install.bat, the DLL, the private Python, the app)
    backup\\    state.json   on/off, Quick mode, which account
                face_profile.npz  face numbers (not a picture)
                credential.user.bin  the Windows password, encrypted with *your* account's
                                     DPAPI key (only your Windows account can decrypt it)

    python backup.py save      (admin) copy current settings/data into backup\\
    python backup.py restore   (admin) put backup\\ back after an upgrade wiped it
"""
from __future__ import annotations

import ctypes
import ctypes.wintypes as wt
import json
import os
import shutil
import sys
import winreg
from pathlib import Path

DATA_DIR = Path(os.environ.get("ProgramData", r"C:\ProgramData")) / "FaceLogin"
PROFILE = DATA_DIR / "face_profile.npz"
CRED = DATA_DIR / "credential.bin"
HOME = Path(os.environ.get("LOCALAPPDATA", Path.home())) / "FaceLogin"
BACKUP = HOME / "backup"
REG_KEY = r"SOFTWARE\FaceLogin"
ENTROPY = b"FaceLogin-credential-v1"          # must match facecp.cpp (machine blob)
USER_ENTROPY = b"FaceLogin-backup-v1"
STATE_KEYS = ("Enabled", "QuickMode", "WaitForKey", "UserSid", "UserName", "Domain")


# ------------------------------------------------------------------ DPAPI

class _BLOB(ctypes.Structure):
    _fields_ = [("cbData", wt.DWORD), ("pbData", ctypes.POINTER(ctypes.c_char))]


def _in(data: bytes):
    buf = ctypes.create_string_buffer(data, len(data))
    return _BLOB(len(data), ctypes.cast(buf, ctypes.POINTER(ctypes.c_char))), buf


def _dpapi(data: bytes, entropy: bytes, protect: bool, machine: bool) -> bytes:
    crypt32, kernel32 = ctypes.windll.crypt32, ctypes.windll.kernel32
    inp, _a = _in(data)
    ent, _b = _in(entropy)
    out = _BLOB()
    flags = 0x1 | (0x4 if machine else 0)       # UI_FORBIDDEN | LOCAL_MACHINE
    fn = crypt32.CryptProtectData if protect else crypt32.CryptUnprotectData
    args = (ctypes.byref(inp), "FaceLogin" if protect else None, ctypes.byref(ent), None, None,
            flags, ctypes.byref(out))
    if not fn(*args):
        raise ctypes.WinError()
    try:
        return ctypes.string_at(out.pbData, out.cbData)
    finally:
        kernel32.LocalFree(out.pbData)


# ------------------------------------------------------------------ registry

def _reg_get(name):
    try:
        with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, REG_KEY) as k:
            return winreg.QueryValueEx(k, name)[0]
    except OSError:
        return None


def _reg_set(name, value):
    with winreg.CreateKeyEx(winreg.HKEY_LOCAL_MACHINE, REG_KEY, 0, winreg.KEY_SET_VALUE) as k:
        kind = winreg.REG_DWORD if isinstance(value, int) else winreg.REG_SZ
        winreg.SetValueEx(k, name, 0, kind, value)


def _write(path: Path, data: bytes) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_suffix(".tmp")
    tmp.write_bytes(data)
    tmp.replace(path)


# ------------------------------------------------------------------ save / restore

def save() -> list[str]:
    """Copy what exists now into the backup. Never deletes a good backup item."""
    done = []
    state = {k: v for k in STATE_KEYS if (v := _reg_get(k)) is not None}
    if state.get("UserSid"):
        _write(BACKUP / "state.json", json.dumps(state, indent=1).encode())
        done.append("settings")
    if PROFILE.exists():
        BACKUP.mkdir(parents=True, exist_ok=True)
        shutil.copy2(PROFILE, BACKUP / "face_profile.npz")
        done.append("face profile")
    if CRED.exists():
        secret = _dpapi(CRED.read_bytes(), ENTROPY, protect=False, machine=True)
        _write(BACKUP / "credential.user.bin", _dpapi(secret, USER_ENTROPY, protect=True, machine=False))
        del secret
        done.append("password")
    return done


def restore() -> list[str]:
    """Fill in only what is missing (after an upgrade wiped it). Existing data wins."""
    done = []
    if not BACKUP.exists():
        return done
    DATA_DIR.mkdir(parents=True, exist_ok=True)
    if not PROFILE.exists() and (BACKUP / "face_profile.npz").exists():
        shutil.copy2(BACKUP / "face_profile.npz", PROFILE)
        done.append("face profile")
    if not CRED.exists() and (BACKUP / "credential.user.bin").exists():
        try:
            secret = _dpapi((BACKUP / "credential.user.bin").read_bytes(), USER_ENTROPY,
                            protect=False, machine=False)
            _write(CRED, _dpapi(secret, ENTROPY, protect=True, machine=True))
            del secret
            done.append("password")
        except OSError as e:
            print(f"Password backup could not be read ({e}); save it again in Setup.")
    state_file = BACKUP / "state.json"
    if state_file.exists() and _reg_get("UserSid") is None:
        state = json.loads(state_file.read_text())
        for k in ("UserSid", "UserName", "Domain", "QuickMode", "WaitForKey"):
            if k in state:
                _reg_set(k, state[k])
        ready = PROFILE.exists() and CRED.exists()
        if state.get("Enabled") == 1 and ready:
            _reg_set("StartCount", 0)
            _reg_set("AutoDisabled", 0)
            _reg_set("Enabled", 1)
        done.append("settings" + (" (face login ON)" if state.get("Enabled") == 1 and ready else ""))
    return done


def delete() -> None:
    shutil.rmtree(BACKUP, ignore_errors=True)


if __name__ == "__main__":
    cmd = sys.argv[1] if len(sys.argv) > 1 else ""
    if cmd == "save":
        items = save()
    elif cmd == "restore":
        items = restore()
    else:
        print(__doc__)
        sys.exit(2)
    print(f"{cmd}: " + (", ".join(items) if items else "nothing to do"))
