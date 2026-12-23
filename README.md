# Face Login for Windows

**Face sign-in for Windows laptops whose webcam doesn't support Windows Hello Face.**

Many laptops have a plain colour (RGB) webcam with no infrared sensor, so Windows Hello Face
is not available. Face Login adds a **Face Login tile** to the Windows sign-in screen that
recognises you with that ordinary webcam, while your normal **password / PIN stays available
the whole time**. Whichever succeeds first signs you in.

- Works on lock (Win + L), restart and power-on
- Two modes: **Secure** (short head turn) and **Quick** (instant, with photo/screen detection)
- About **0.9 s** from key press to signed in (models pre-loaded while the lock screen is up)
- 100 % offline: face data is stored as numbers only, never photos, never sent anywhere
- Built safety-first: it can never lock you out of Windows

> **Honest note:** a normal webcam has no depth sensor. Face Login stops printed photos and
> phone screens, but it is a **convenience** login, not high security. See [Security](#security).

---

## Table of contents
- [Easy install (beta)](#easy-install-beta)
- [How it looks](#how-it-looks)
- [How it works](#how-it-works)
- [Recognition and liveness](#recognition-and-liveness)
- [Signing in](#signing-in)
- [Speed](#speed)
- [Safety design](#safety-design)
- [Surviving Windows feature upgrades](#surviving-windows-feature-upgrades)
- [Security](#security)
- [Project structure](#project-structure)
- [Build](#build)
- [Install and use](#install-and-use)
- [Testing without installing](#testing-without-installing)
- [Configuration](#configuration)
- [Uninstall](#uninstall)
- [Credits](#credits)

---

## Easy install (beta)

No Python or compiler needed. To build it yourself instead, see [Build](#build).

1. Download the zip from the [beta release](https://github.com/singhemendra05/face-login/releases/tag/v0.1.0-beta) and unzip the whole folder.
2. On a Windows account that is an administrator, double-click `Install.bat` and choose **Yes**.
3. In Setup: **Enroll my face**, **Test face check**, **Save my Windows password**, then **Turn face login ON**.
4. Press **Win + L** and look at the camera.

This is a beta and has not been tested on many laptops, so keep your password or PIN. The app is
not signed, so Windows may show a warning. Your Windows password is stored encrypted on your PC,
but an administrator of that PC could still recover it.

---

## How it looks

On the Windows sign-in screen you see two options side by side:

1. **Face Login**: scans your face and signs you in.
2. **Password / PIN**: Windows' own option, completely unchanged.

With **"Stay locked until I press a key"** turned on (the default):

1. You lock the PC. The tile quietly starts the face helper, which loads all AI models but
   keeps the **camera OFF**.
2. You press a key (or move the mouse).
3. The camera turns on, your face is checked, and you are signed in.

---

## How it works

```
Sign-in screen (LogonUI.exe)
 ├─ Password / PIN                   ← Windows, untouched
 └─ Face Login tile                  ← FaceLoginCP.dll  (C++ Credential Provider)
        │  starts (as SYSTEM, no window)
        ▼
     facecheck.py   (private embedded Python)
        ├─ YuNet        → face detection          (OpenCV DNN)
        ├─ SFace        → 128-number face embedding + cosine match
        ├─ Liveness     → head-turn 3D check       (Secure mode)
        └─ MiniFASNet   → photo / screen detector  (Quick mode)
        │  prints RESULT:OK
        ▼
     tile decrypts the saved password (DPAPI) → KERB_INTERACTIVE_UNLOCK_LOGON → signed in
```

The tile (a small C++ DLL) and the helper (Python + OpenCV) talk over pipes, one line at a time:

| Line | Direction | Meaning |
|---|---|---|
| `READY` | helper → tile | everything loaded, camera still off |
| `GO` | tile → helper | user pressed a key: turn the camera on and scan |
| `STATUS:<text>` | helper → tile | shown under "Face Login" on the tile |
| `RESULT:OK` | helper → tile | face matched and liveness passed |
| `RESULT:FAIL:<code>` | helper → tile | anything else; the password option works as normal |

Keeping the camera and AI in a separate process means a crash there can never take down
the sign-in screen.

---

## Recognition and liveness

### Enrollment
Setup captures **20 samples** of your face (at least 0.25 s apart, so poses differ). Each one
becomes a 128-number SFace embedding. Only these numbers are stored, never images.

### Each frame
1. **YuNet** finds the face (confidence ≥ 0.80, face ≥ 90 px wide, blurry frames skipped).
2. **SFace** computes the embedding and compares it with yours by cosine similarity.
3. A frame matches at **≥ 0.45**. OpenCV suggests 0.363; Face Login is stricter on purpose,
   because a false accept is worse than a retry.

### Secure mode: head-turn liveness
- Recognise you facing the camera (3 matching frames in a row).
- Turn your head slightly and back.
- On a real head, the nose tip moves sideways relative to the eyes (it sticks out in 3D).
  On a flat photo the nose is on the same plane as the eyes, so the ratio barely changes.
  A swing of about **0.12** (≈ 17° turn) is required.
- Identity is checked **before and after** the turn and the face is tracked continuously,
  so nobody can swap faces mid-check. Each step has an 8 s limit.

### Quick mode: instant, no head turn
- Every frame must **match your face** *and* pass two **MiniFASNet** anti-spoofing models
  (MiniFASNetV2 + MiniFASNetV1SE) with a real-face score **≥ 0.80**.
- It needs **5 passing frames out of the last 7**, so one noisy frame doesn't restart it.
- Printed photos and phone/tablet screens are rejected with *"Photo or screen detected"*.

---

## Signing in

Face recognition alone cannot log in to Windows; Windows needs your password.

1. In Setup you save your Windows password once (it is verified before saving).
2. It is encrypted with **Windows DPAPI (machine key)** and stored in
   `C:\ProgramData\FaceLogin`, readable only by SYSTEM and Administrators.
3. On a successful face check, the tile decrypts it, builds a standard
   `KERB_INTERACTIVE_UNLOCK_LOGON` package and hands it to Windows.

If you change your Windows password, save the new one in Setup again.

---

## Speed

| Optimisation | Effect |
|---|---|
| **Pre-warm**: helper starts with `--wait` when the lock screen appears; Python, OpenCV and models load in advance | ~1.5 s of loading removed from the critical path |
| Camera resolution passed in the `VideoCapture` open parameters (setting it afterwards restarts the camera) | ~0.4 s saved |
| Camera opens on a background thread in parallel with model loading | overlapped |
| Tile signs in on `RESULT:OK` without waiting for camera release | ~0.3 s saved |

Measured result: **about 0.9 s** from key press to sign-in. The idle pre-warmed helper uses
about 83 MB of RAM.

### "Stay locked until I press a key" (`WaitForKey`)
- The tile polls the session's last-input time (`GetLastInputInfo`) every 50 ms.
- Input in the first **1.5 s** after locking is ignored (letting go of Win + L).
- Shift is excluded, because Shift is the emergency skip key.
- Mouse movement also counts as input.
- Set to 0 to scan as soon as the tile appears.

---

## Safety design

Built so that you **never need Windows recovery**.

| Protection | What it does |
|---|---|
| **Credential Provider, not a filter** | It only *adds* a tile. Password / PIN can never be hidden. |
| **Off until you turn it on** | Installs disabled; Setup enables it only after face + password are saved. |
| **Crash-loop guard** | If the tile loads **8 times without a successful sign-in**, it switches itself off. |
| **Hold Shift** | Hold Shift while the sign-in screen appears to skip Face Login for that screen. |
| **Isolated helper** | Camera and AI run in a separate process; a failure just shows a message on the tile. |
| **Fails closed** | Missing files, camera, password or settings → the tile hides itself. |
| **Hard time limit** | One scan is capped at **40 s**, and the camera is released afterwards. |
| **One-click removal** | `Uninstall.bat` deletes the registration key first, removing the tile instantly. |

---

## Surviving Windows feature upgrades

A Windows feature upgrade can remove Program Files, ProgramData and the sign-in
registration. Face Login recovers automatically:

- `backup.py` keeps a copy in `%LOCALAPPDATA%\FaceLogin` (user profiles survive upgrades):
  `package\` (the installer) and `backup\` (settings, face embedding, and the password
  encrypted with **your own account's** DPAPI key).
- `repair_check.py` runs at each sign-in from `HKCU\...\Run`. If the tile or DLL is missing,
  it runs `install.ps1 -Restore`: **one UAC "Yes"** and Face Login is back, ON, with no
  re-enrolling.

---

## Security

- A normal webcam has **no depth or IR sensor**. Secure mode defeats photos, but a replayed
  **video** of you turning your head could pass.
- Quick mode rejects printed photos and phone screens, but cannot reliably stop a good 3D
  mask or a high-quality video on a large monitor. Secure mode is stronger.
- The password is stored DPAPI-encrypted in a SYSTEM/Administrators-only folder.
- Face data is numbers only, stays on the PC, and nothing uses the network.
- Your password / PIN remains your master key: don't forget it.

---

## Project structure

```
face-login/
├─ credential_provider/
│   ├─ facecp.cpp          Sign-in tile (ICredentialProvider / ICredentialProviderCredential)
│   ├─ facecp.def          DLL exports
│   └─ harness.cpp         Loads the DLL without registering it, for safe testing
├─ face_core/
│   ├─ engine.py           Camera + YuNet detection + SFace recognition
│   ├─ check.py            One full check (Secure / Quick), pre-warm, status callbacks
│   ├─ liveness.py         Head-turn liveness state machine
│   ├─ antispoof.py        MiniFASNet photo/screen detection
│   ├─ profile_store.py    Save / load the face embedding
│   ├─ settings.py         Reads Face Login settings
│   ├─ config.py           All thresholds and timings
│   └─ ui.py               Preview-window drawing helpers
├─ facecheck.py            Helper the tile launches (--wait, --probe)
├─ setup_app.py            "Face Login Setup" window
├─ backup.py               Upgrade-proof backup / restore
├─ repair_check.py         Auto-repair after Windows upgrades
├─ enroll.py / verify.py   Developer tools (enroll, test with preview)
├─ installer/              Install.bat, Uninstall.bat and their PowerShell scripts
├─ models/                 YuNet, SFace, MiniFASNetV2, MiniFASNetV1SE (ONNX)
└─ build.ps1               Builds dist\FaceLogin
```

---

## Build

Requirements:
- Windows 10/11 x64
- Python 3.14 (for the venv)
- [llvm-mingw](https://github.com/mstorsjo/llvm-mingw) and the Python **embeddable** zip
  (named `pyembed.zip`), both placed in `%LOCALAPPDATA%\FaceLoginBuild`

```powershell
git clone https://github.com/singhemendra05/face-login
cd face-login
python -m venv .venv
.venv\Scripts\python.exe -m pip install -r requirements.txt
powershell -ExecutionPolicy Bypass -File build.ps1      # → dist\FaceLogin
```

`build.ps1` compiles `FaceLoginCP.dll`, a test DLL and `harness.exe` into `build\`, then
packages the DLL, a private Python runtime and the app files into `dist\FaceLogin`.

---

## Install and use

1. Run `dist\FaceLogin\Install.bat` (one administrator prompt). It installs to
   `C:\Program Files\FaceLogin` and opens **Face Login Setup**.
2. In Setup:
   - **Enroll my face**
   - **Test face check**
   - **Save my Windows password**
   - Optional: **Quick mode** and **Stay locked until I press a key**
   - **Turn face login ON**
3. Press **Win + L** and look at the camera.

Setup also has **Delete my face data and saved password**.

---

## Testing without installing

```powershell
build\harness.exe build\FaceLoginCP_test.dll
```

The test build reads its settings from `HKCU` and never touches `HKLM`, so the tile logic
(logon/unlock sign-in, not recognised, crash-loop auto-disable, wait-for-key, helper crash and
restart, real camera) can be tested without registering anything with Windows.

Developer tools:
```powershell
.venv\Scripts\python.exe enroll.py           # enroll (dev profile in %LOCALAPPDATA%\FaceLogin)
.venv\Scripts\python.exe verify.py           # full check with a preview window
.venv\Scripts\python.exe enroll.py --delete  # remove dev face data
```

---

## Configuration

Thresholds live in `face_core/config.py`:

| Setting | Default | Meaning |
|---|---|---|
| `MATCH_THRESHOLD` | 0.45 | SFace cosine similarity needed |
| `MATCH_FRAMES_NEEDED` | 3 | matching frames before the head turn (Secure) |
| `QUICK_MATCH_FRAMES` / `QUICK_WINDOW_FRAMES` | 5 / 7 | Quick mode: passing frames out of recent frames |
| `REAL_THRESHOLD` | 0.80 | MiniFASNet real-face score needed |
| `TURN_DELTA` | 0.12 | head-turn swing needed (≈ 17°) |
| `ENROLL_SAMPLES` | 20 | samples captured at enrollment |

Runtime settings (Enabled, QuickMode, WaitForKey, …) are stored under
`HKLM\SOFTWARE\FaceLogin` and changed through Setup.

---

## Uninstall

- Setup → **Turn face login OFF**, or
- `Uninstall.bat` to remove everything, including the backup copy and the repair checker.

---

## Credits

- Face detection and recognition models: [OpenCV model zoo](https://github.com/opencv/opencv_zoo)
  (YuNet, SFace)
- Anti-spoofing models: MiniFASNet from Silent-Face-Anti-Spoofing, ONNX export by
  yakhyo/face-anti-spoofing, Apache-2.0 (see `models/LICENSE-MiniFASNet.txt`)
