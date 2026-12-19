"""Face Login Setup - enroll your face, save your Windows password, turn face login on/off.

Runs as administrator (the sign-in data lives in a SYSTEM/Administrators-only folder).
"""
import ctypes
import ctypes.wintypes as wt
import os
import subprocess
import sys
import tkinter as tk
import winreg
from pathlib import Path
from tkinter import messagebox, ttk

APP_DIR = Path(__file__).resolve().parent
sys.path.insert(0, str(APP_DIR))
import backup  # noqa: E402  (keeps a copy that survives Windows upgrades)
DATA_DIR = Path(os.environ.get("ProgramData", r"C:\ProgramData")) / "FaceLogin"
os.environ["FACELOGIN_DATA_DIR"] = str(DATA_DIR)
PROFILE = DATA_DIR / "face_profile.npz"
CRED = DATA_DIR / "credential.bin"
REG_KEY = r"SOFTWARE\FaceLogin"
ENTROPY = b"FaceLogin-credential-v1"   # must match facecp.cpp
NO_WINDOW = 0x08000000


# ------------------------------------------------------------------ Windows helpers

class DATA_BLOB(ctypes.Structure):
    _fields_ = [("cbData", wt.DWORD), ("pbData", ctypes.POINTER(ctypes.c_char))]


def _blob(data: bytes):
    buf = ctypes.create_string_buffer(data, len(data))
    return DATA_BLOB(len(data), ctypes.cast(buf, ctypes.POINTER(ctypes.c_char))), buf


def dpapi_protect_machine(data: bytes) -> bytes:
    crypt32, kernel32 = ctypes.windll.crypt32, ctypes.windll.kernel32
    inp, _a = _blob(data)
    ent, _b = _blob(ENTROPY)
    out = DATA_BLOB()
    CRYPTPROTECT_UI_FORBIDDEN, CRYPTPROTECT_LOCAL_MACHINE = 0x1, 0x4
    if not crypt32.CryptProtectData(ctypes.byref(inp), "FaceLogin", ctypes.byref(ent), None, None,
                                    CRYPTPROTECT_UI_FORBIDDEN | CRYPTPROTECT_LOCAL_MACHINE,
                                    ctypes.byref(out)):
        raise ctypes.WinError()
    try:
        return ctypes.string_at(out.pbData, out.cbData)
    finally:
        kernel32.LocalFree(out.pbData)


LOGON_ERRORS = {
    1326: ("Windows says this password doesn't match your account.\n\n"
           "• Type the password you use on the sign-in screen (not a PIN)\n"
           "• Check Caps Lock and the keyboard language (ENG)\n"
           "• Tip: tick 'Show password' to see what you typed"),
    1327: ("Your account has a blank password, or a sign-in restriction applies.\n"
           "Face login needs a real password: set one in Settings > Accounts > Sign-in options."),
    1909: "Your account is temporarily locked after too many wrong tries. Wait 10 minutes and try again.",
    1330: "Your password has expired. Change it first, then try again.",
    1331: "Your account is disabled.",
}
WRONG_PASSWORD = 1326


def check_password(user: str, domain: str, password: str) -> int:
    """0 if Windows accepts the password, otherwise the Windows error code."""
    advapi32 = ctypes.WinDLL("advapi32", use_last_error=True)
    token = wt.HANDLE()
    ok = advapi32.LogonUserW(ctypes.c_wchar_p(user), ctypes.c_wchar_p(domain), ctypes.c_wchar_p(password),
                             2, 0, ctypes.byref(token))
    if ok:
        ctypes.windll.kernel32.CloseHandle(token)
        return 0
    return ctypes.get_last_error() or -1


def current_user():
    out = subprocess.run(["whoami", "/user", "/fo", "csv", "/nh"], capture_output=True, text=True,
                         creationflags=NO_WINDOW).stdout.strip()
    qualified, sid = [p.strip('"') for p in out.split('","')]
    domain, user = qualified.split("\\", 1)
    return domain, user, sid


def is_admin() -> bool:
    try:
        return bool(ctypes.windll.shell32.IsUserAnAdmin())
    except OSError:
        return False


def reg_get(name, default=None):
    try:
        with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, REG_KEY) as k:
            return winreg.QueryValueEx(k, name)[0]
    except OSError:
        return default


def reg_set(name, value):
    with winreg.CreateKeyEx(winreg.HKEY_LOCAL_MACHINE, REG_KEY, 0, winreg.KEY_SET_VALUE) as k:
        if isinstance(value, int):
            winreg.SetValueEx(k, name, 0, winreg.REG_DWORD, value)
        else:
            winreg.SetValueEx(k, name, 0, winreg.REG_SZ, value)


def profile_samples() -> int:
    if not PROFILE.exists():
        return 0
    try:
        import numpy as np
        with np.load(PROFILE) as d:
            return int(d["embeddings"].shape[0])
    except Exception:
        return 0


# ------------------------------------------------------------------ UI

class SetupApp(tk.Tk):
    def __init__(self):
        super().__init__()
        self.title("Face Login Setup")
        self.resizable(False, False)
        self.domain, self.user, self.sid = current_user()
        pad = {"padx": 14, "pady": 4}

        ttk.Label(self, text="Face Login", font=("Segoe UI", 18, "bold")).grid(row=0, column=0, columnspan=2, sticky="w", **pad)
        ttk.Label(self, text=f"Account: {self.domain}\\{self.user}", foreground="#555").grid(row=1, column=0, columnspan=2, sticky="w", padx=14)

        self.status = ttk.Label(self, justify="left", font=("Segoe UI", 10))
        self.status.grid(row=2, column=0, columnspan=2, sticky="w", padx=14, pady=10)

        steps = [
            ("1. Enroll my face", self.enroll),
            ("Add more samples (other light / glasses)", self.enroll_add),
            ("2. Test face check (turn head slightly)", self.test_face),
            ("3. Save my Windows password", self.save_password),
        ]
        r = 3
        for text, cmd in steps:
            ttk.Button(self, text=text, command=cmd, width=44).grid(row=r, column=0, columnspan=2, **pad)
            r += 1
        self.quick = tk.BooleanVar(value=reg_get("QuickMode", 0) == 1)
        ttk.Checkbutton(self, text="Quick mode: sign in instantly when it sees my face (no head turn, no blink)",
                        variable=self.quick, command=self.set_quick).grid(
            row=r, column=0, columnspan=2, sticky="w", padx=14, pady=(10, 0))
        ttk.Label(self, wraplength=360, foreground="#a15c00", justify="left", text=(
            "A photo check blocks printed photos and phone/tablet screens. The head turn is still safer "
            "against a good mask or a large-monitor video."
        )).grid(row=r + 1, column=0, columnspan=2, sticky="w", padx=34)
        r += 2
        self.wait_key = tk.BooleanVar(value=reg_get("WaitForKey", 1) == 1)
        ttk.Checkbutton(self, text="Stay locked until I press a key (then scan my face)",
                        variable=self.wait_key, command=self.set_wait_key).grid(
            row=r, column=0, columnspan=2, sticky="w", padx=14, pady=(8, 0))
        ttk.Label(self, wraplength=360, foreground="#555", justify="left", text=(
            "After Win + L, a restart or switching on, press Enter: the lock screen goes up and "
            "the camera scans. Off: the camera starts as soon as the lock screen appears."
        )).grid(row=r + 1, column=0, columnspan=2, sticky="w", padx=34)
        r += 2
        self.toggle_btn = ttk.Button(self, command=self.toggle, width=44)
        self.toggle_btn.grid(row=r, column=0, columnspan=2, padx=14, pady=(12, 4))
        ttk.Button(self, text="Delete my face data and saved password", command=self.delete_all,
                   width=44).grid(row=r + 1, column=0, columnspan=2, **pad)
        ttk.Label(self, wraplength=360, foreground="#555", justify="left", text=(
            "Your normal password and PIN always keep working. Face login only adds an extra "
            "option on the sign-in screen. Hold SHIFT on the sign-in screen to skip it."
        )).grid(row=r + 2, column=0, columnspan=2, sticky="w", padx=14, pady=(8, 14))
        self.refresh()

    def set_quick(self):
        if self.quick.get() and not messagebox.askyesno(
                "Face Login", "Quick mode signs you in as soon as your face is recognised, with no "
                "head turn or blink. A photo check rejects printed photos and phone screens.\n\n"
                "It is less strict than the head turn against a good mask or a video on a large "
                "monitor.\n\nTurn on Quick mode?"):
            self.quick.set(False)
            return
        reg_set("QuickMode", 1 if self.quick.get() else 0)
        self.refresh()

    def set_wait_key(self):
        reg_set("WaitForKey", 1 if self.wait_key.get() else 0)
        self.refresh()

    # ---- state
    def ready(self):
        return profile_samples() > 0 and CRED.exists() and reg_get("UserSid") == self.sid

    def refresh(self):
        try:
            backup.save()
        except OSError:
            pass
        n = profile_samples()
        enabled = reg_get("Enabled", 0) == 1
        lines = [
            f"{'✔' if n else '✖'}  Face enrolled" + (f" ({n} samples)" if n else ""),
            f"{'✔' if CRED.exists() else '✖'}  Windows password saved (encrypted)",
            f"{'✔' if enabled else '✖'}  Face login is {'ON' if enabled else 'OFF'}",
        ]
        if reg_get("AutoDisabled", 0) == 1 and not enabled:
            lines.append("⚠  Face login switched itself off after a problem.\n"
                         "    Turn it on again; see provider.log in ProgramData\\FaceLogin.")
        self.status.config(text="\n".join(lines))
        self.toggle_btn.config(text="Turn face login OFF" if enabled else "Turn face login ON")

    # ---- actions
    def _run(self, script, *args):
        self.withdraw()
        try:
            res = subprocess.run([sys.executable, str(APP_DIR / script), *args], cwd=APP_DIR,
                                 capture_output=True, text=True, creationflags=NO_WINDOW)
            return res.returncode, (res.stdout + res.stderr).strip()
        finally:
            self.deiconify()
            self.refresh()

    def enroll(self, add=False):
        if not add and profile_samples() and not messagebox.askyesno(
                "Face Login", "Replace your existing face profile?"):
            return
        messagebox.showinfo("Face Login", "A camera window will open.\nLook at the camera and follow "
                            "the text: straight, slightly left, right, up, down.\nEsc cancels.")
        code, out = self._run("enroll.py", *(["--add"] if add else []))
        (messagebox.showinfo if code == 0 else messagebox.showwarning)("Face Login", out or "Done")

    def enroll_add(self):
        if not profile_samples():
            messagebox.showwarning("Face Login", "Enroll your face first.")
            return
        self.enroll(add=True)

    def test_face(self):
        if not profile_samples():
            messagebox.showwarning("Face Login", "Enroll your face first.")
            return
        quick = reg_get("QuickMode", 0) == 1
        messagebox.showinfo("Face Login", "Look at the camera." if quick else
                            "Look at the camera. When asked, slowly turn your head a "
                            "little to one side, then look back.")
        code, out = self._run("verify.py", *(["--no-liveness"] if quick else []))
        if code == 0:
            messagebox.showinfo("Face Login", "Face recognised (photo check passed)." if quick else
                                "Face recognised and liveness passed.")
        else:
            messagebox.showwarning("Face Login", "Not recognised.\n\n" + out[-400:] +
                                   "\n\nTry better light or 'Add more samples'.")

    def save_password(self):
        dlg = tk.Toplevel(self)
        dlg.title("Save Windows password")
        dlg.resizable(False, False)
        dlg.grab_set()
        ttk.Label(dlg, wraplength=330, justify="left", text=(
            f"Enter the Windows password for {self.domain}\\{self.user} (your password, not your PIN).\n\n"
            "It is checked with Windows, then stored encrypted so only the sign-in screen can use it.")
        ).pack(padx=14, pady=(14, 8))
        var = tk.StringVar()
        entry = ttk.Entry(dlg, textvariable=var, show="•", width=36)
        entry.pack(padx=14)
        entry.focus_set()
        show = tk.BooleanVar()
        ttk.Checkbutton(dlg, text="Show password", variable=show,
                        command=lambda: entry.config(show="" if show.get() else "•")).pack(padx=14, pady=(6, 0), anchor="w")

        def ok(*_):
            pwd = var.get()
            if not pwd:
                messagebox.showerror("Face Login", "Please type your password.", parent=dlg)
                return
            code = check_password(self.user, self.domain, pwd)
            if code == WRONG_PASSWORD or code in LOGON_ERRORS:
                messagebox.showerror("Face Login", LOGON_ERRORS.get(code, "") +
                                     f"\n\nNothing was saved. (Windows code {code})", parent=dlg)
                return
            if code != 0 and not messagebox.askyesno(
                    "Face Login",
                    f"Windows couldn't check the password here (code {code}). This can happen even "
                    "when the password is right.\n\nSave it anyway? If it's wrong, face sign-in will "
                    "just fail and you'll use your password as normal.", parent=dlg):
                return
            var.set("")
            DATA_DIR.mkdir(parents=True, exist_ok=True)
            tmp = CRED.with_suffix(".tmp")
            tmp.write_bytes(dpapi_protect_machine(pwd.encode("utf-16-le")))
            tmp.replace(CRED)
            del pwd
            reg_set("UserSid", self.sid)
            reg_set("UserName", self.user)
            reg_set("Domain", self.domain)
            dlg.destroy()
            self.refresh()
            messagebox.showinfo("Face Login", "Password checked and saved (encrypted).")

        entry.bind("<Return>", ok)
        ttk.Button(dlg, text="Check and save", command=ok).pack(pady=12)

    def toggle(self):
        if reg_get("Enabled", 0) == 1:
            reg_set("Enabled", 0)
        else:
            if not self.ready():
                messagebox.showwarning("Face Login", "Do steps 1 and 3 first (enroll face, save password).")
                return
            reg_set("StartCount", 0)
            reg_set("AutoDisabled", 0)
            reg_set("Enabled", 1)
            messagebox.showinfo("Face Login", "Face login is ON.\n\nLock the screen (Win + L) to try it. "
                                "Your password still works as before.")
        self.refresh()

    def delete_all(self):
        if not messagebox.askyesno("Face Login", "Turn face login off and delete your face data and saved password?"):
            return
        reg_set("Enabled", 0)
        for f in (PROFILE, CRED):
            try:
                f.unlink()
            except FileNotFoundError:
                pass
        backup.delete()
        self.refresh()


if __name__ == "__main__":
    if not is_admin():
        # Re-launch elevated (one UAC prompt).
        params = " ".join(f'"{a}"' for a in [str(Path(__file__).resolve()), *sys.argv[1:]])
        ctypes.windll.shell32.ShellExecuteW(None, "runas", sys.executable, params, None, 1)
        sys.exit(0)
    SetupApp().mainloop()
