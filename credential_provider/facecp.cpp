// Face Login - Windows Credential Provider (the "Face Login" tile on the sign-in screen).
//
// Design (see README "Safety"):
//   * It only ADDS a sign-in option. It is NOT a credential-provider filter, so the
//     normal Password / PIN options are never hidden or changed.
//   * It does almost nothing itself: the camera + AI run in a separate helper process
//     (python facecheck.py). If that helper fails, the tile just shows a message.
//   * Scanning starts when the user touches the keyboard or mouse on the lock screen
//     (WaitForKey=1, the default): press Enter, the picture goes up, the camera scans.
//     Until then it stays locked with the camera off. Input in the first 1.5 s (letting go
//     of Win+L) doesn't count. With WaitForKey=0 it starts at once.
//     For speed, the helper is started as soon as the lock screen is up: it loads Python,
//     OpenCV and the models, then waits with the camera OFF for a "GO" line on its stdin.
//     A key press sends "GO", so only the camera itself is left to start.
//     Face and password work in parallel: whichever succeeds first signs you in.
//   * Safety switches: disabled unless Enabled=1; hold SHIFT to skip it for that screen;
//     auto-disables itself if it was loaded many times without a successful sign-in
//     (crash-loop protection); disabled if any file it needs is missing.
//   * No C++ exceptions, no STL, only system DLLs.

#ifndef UNICODE
#define UNICODE
#endif
#define _WIN32_WINNT 0x0A00            // Windows 10+: needed for the V2 (per-user) provider interfaces
#define NTDDI_VERSION 0x0A000000
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <ntsecapi.h>
#include <credentialprovider.h>
#include <shlwapi.h>
#include <wincrypt.h>
#include <strsafe.h>
#include <new>

// {7E773AB7-4AF8-4FCF-B1CD-60E926AF39AD}
static const CLSID CLSID_FaceLoginProvider =
    {0x7e773ab7, 0x4af8, 0x4fcf, {0xb1, 0xcd, 0x60, 0xe9, 0x26, 0xaf, 0x39, 0xad}};

// Field-type GUIDs from credentialprovider.h (defined here so we don't depend on uuid.lib)
static const GUID kGuidProviderLogo  = {0x2d837775, 0xf6cd, 0x464e, {0xa7, 0x45, 0x48, 0x2f, 0xd0, 0xb4, 0x74, 0x93}};
static const GUID kGuidProviderLabel = {0x286bbff3, 0xbad4, 0x438f, {0xb0, 0x07, 0x79, 0xb7, 0x26, 0x7c, 0x3d, 0x48}};

#ifdef FACELOGIN_TEST
static const HKEY kRegRoot = HKEY_CURRENT_USER;     // test build: never touches HKLM
#else
static const HKEY kRegRoot = HKEY_LOCAL_MACHINE;
#endif
static const wchar_t kRegKey[] = L"SOFTWARE\\FaceLogin";
static const DWORD kMaxStartsWithoutSignIn = 8;      // crash-loop protection
static const DWORD kScanDeadlineMs = 40000;           // hard cap on one helper run

static HINSTANCE g_hinst = nullptr;
static LONG g_dllRefs = 0;
static void DllAddRef() { InterlockedIncrement(&g_dllRefs); }
static void DllRelease() { InterlockedDecrement(&g_dllRefs); }

// ---------------------------------------------------------------- small helpers

static DWORD RegGetDword(PCWSTR name, DWORD def) {
    DWORD v = 0, cb = sizeof(v);
    return RegGetValueW(kRegRoot, kRegKey, name, RRF_RT_REG_DWORD, nullptr, &v, &cb) == ERROR_SUCCESS ? v : def;
}
static void RegSetDword(PCWSTR name, DWORD v) {
    RegSetKeyValueW(kRegRoot, kRegKey, name, REG_DWORD, &v, sizeof(v));
}
static bool RegGetStr(PCWSTR name, wchar_t* buf, DWORD cch) {
    DWORD cb = cch * sizeof(wchar_t);
    buf[0] = 0;
    return RegGetValueW(kRegRoot, kRegKey, name, RRF_RT_REG_SZ, nullptr, buf, &cb) == ERROR_SUCCESS && buf[0];
}

[[maybe_unused]] static void ModuleDir(wchar_t* buf, DWORD cch) {
    GetModuleFileNameW(g_hinst, buf, cch);
    PathRemoveFileSpecW(buf);
}

static void DataDir(wchar_t* buf, DWORD cch) {
#ifdef FACELOGIN_TEST
    ExpandEnvironmentStringsW(L"%LOCALAPPDATA%\\FaceLogin", buf, cch);
#else
    ExpandEnvironmentStringsW(L"%ProgramData%\\FaceLogin", buf, cch);
#endif
}

static void Log(PCWSTR fmt, ...) {
    wchar_t path[MAX_PATH], line[512], msg[400];
    DataDir(path, MAX_PATH);
    PathAppendW(path, L"provider.log");
    va_list ap;
    va_start(ap, fmt);
    StringCchVPrintfW(msg, ARRAYSIZE(msg), fmt, ap);
    va_end(ap);
    SYSTEMTIME st;
    GetLocalTime(&st);
    StringCchPrintfW(line, ARRAYSIZE(line), L"%04u-%02u-%02u %02u:%02u:%02u [%lu] %s\r\n",
                     st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond,
                     GetCurrentProcessId(), msg);
    HANDLE h = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    LARGE_INTEGER size{};
    if (GetFileSizeEx(h, &size) && size.QuadPart > 512 * 1024) {   // keep it small
        SetFilePointer(h, 0, nullptr, FILE_BEGIN);
        SetEndOfFile(h);
    }
    char utf8[1024];
    int n = WideCharToMultiByte(CP_UTF8, 0, line, -1, utf8, sizeof(utf8), nullptr, nullptr);
    DWORD w;
    if (n > 1) WriteFile(h, utf8, n - 1, &w, nullptr);
    CloseHandle(h);
}

// Paths of the helper. Release: next to the DLL. Test build: from HKCU (dev venv).
static bool HelperCommand(wchar_t* cmd, DWORD cch, wchar_t* workDir, DWORD cchDir) {
    wchar_t py[MAX_PATH], script[MAX_PATH];
#ifdef FACELOGIN_TEST
    if (!RegGetStr(L"PythonExe", py, MAX_PATH) || !RegGetStr(L"Script", script, MAX_PATH)) return false;
#else
    wchar_t dir[MAX_PATH];
    ModuleDir(dir, MAX_PATH);
    StringCchCopyW(py, MAX_PATH, dir);
    PathAppendW(py, L"python\\python.exe");
    StringCchCopyW(script, MAX_PATH, dir);
    PathAppendW(script, L"app\\facecheck.py");
#endif
    if (!PathFileExistsW(py) || !PathFileExistsW(script)) return false;
    StringCchCopyW(workDir, cchDir, script);
    PathRemoveFileSpecW(workDir);
    // --wait: the helper loads everything, then keeps the camera OFF until we send "GO".
    return SUCCEEDED(StringCchPrintfW(cmd, cch, L"\"%s\" -E -s \"%s\" --wait", py, script));
}

static bool CredentialFile(wchar_t* buf, DWORD cch) {
    DataDir(buf, cch);
    PathAppendW(buf, L"credential.bin");
    return PathFileExistsW(buf) != FALSE;
}

// Decrypt the saved Windows password (DPAPI, machine scope; file is SYSTEM/Admins-only).
static const char kEntropy[] = "FaceLogin-credential-v1";
static bool LoadPassword(wchar_t* out, DWORD cch) {
    wchar_t path[MAX_PATH];
    if (!CredentialFile(path, MAX_PATH)) return false;
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    BYTE enc[4096];
    DWORD got = 0;
    BOOL ok = ReadFile(h, enc, sizeof(enc), &got, nullptr);
    CloseHandle(h);
    if (!ok || got == 0) return false;
    DATA_BLOB in{got, enc}, ent{(DWORD)(sizeof(kEntropy) - 1), (BYTE*)kEntropy}, plain{};
    if (!CryptUnprotectData(&in, nullptr, &ent, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &plain))
        return false;
    bool good = plain.cbData % 2 == 0 && plain.cbData / 2 < cch;
    if (good) {
        memcpy(out, plain.pbData, plain.cbData);
        out[plain.cbData / 2] = 0;
    }
    SecureZeroMemory(plain.pbData, plain.cbData);
    LocalFree(plain.pbData);
    return good;
}

// Build KERB_INTERACTIVE_UNLOCK_LOGON with strings packed after the struct
// (Buffer fields hold offsets), exactly what LogonUI expects from providers.
static HRESULT PackLogon(CREDENTIAL_PROVIDER_USAGE_SCENARIO cpus, PCWSTR domain, PCWSTR user,
                         PCWSTR pwd, BYTE** out, DWORD* cbOut) {
    size_t cd = wcslen(domain) * 2, cu = wcslen(user) * 2, cp = wcslen(pwd) * 2;
    if (cd > 0xFFF0 || cu > 0xFFF0 || cp > 0xFFF0) return E_INVALIDARG;
    DWORD total = (DWORD)(sizeof(KERB_INTERACTIVE_UNLOCK_LOGON) + cd + cu + cp);
    BYTE* buf = (BYTE*)CoTaskMemAlloc(total);
    if (!buf) return E_OUTOFMEMORY;
    ZeroMemory(buf, total);
    auto* kiul = (KERB_INTERACTIVE_UNLOCK_LOGON*)buf;
    KERB_INTERACTIVE_LOGON* kil = &kiul->Logon;
    kil->MessageType = cpus == CPUS_UNLOCK_WORKSTATION ? KerbWorkstationUnlockLogon : KerbInteractiveLogon;
    BYTE* p = buf + sizeof(KERB_INTERACTIVE_UNLOCK_LOGON);
    struct { UNICODE_STRING* us; PCWSTR s; size_t cb; } parts[] = {
        {&kil->LogonDomainName, domain, cd}, {&kil->UserName, user, cu}, {&kil->Password, pwd, cp}};
    for (auto& part : parts) {
        part.us->Length = part.us->MaximumLength = (USHORT)part.cb;
        part.us->Buffer = part.cb ? (PWSTR)(ULONG_PTR)(p - buf) : nullptr;
        memcpy(p, part.s, part.cb);
        p += part.cb;
    }
    *out = buf;
    *cbOut = total;
    return S_OK;
}

static HRESULT NegotiatePackage(ULONG* pkg) {
    HANDLE lsa;
    if (LsaConnectUntrusted(&lsa) != 0) return E_FAIL;
    char name[] = "Negotiate";
    LSA_STRING ls{(USHORT)(sizeof(name) - 1), (USHORT)sizeof(name), name};
    NTSTATUS st = LsaLookupAuthenticationPackage(lsa, &ls, pkg);
    LsaDeregisterLogonProcess(lsa);
    return st == 0 ? S_OK : E_FAIL;
}

// Small generated icon (blue circle with a simple face) so we ship no image files.
static HBITMAP MakeLogo() {
    const int S = 128;
    BITMAPINFO bi{};
    bi.bmiHeader = {sizeof(BITMAPINFOHEADER), S, -S, 1, 32, BI_RGB};
    void* bits = nullptr;
    HDC dc = CreateCompatibleDC(nullptr);
    HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!bmp) { DeleteDC(dc); return nullptr; }
    HGDIOBJ old = SelectObject(dc, bmp);
    RECT r{0, 0, S, S};
    HBRUSH bg = CreateSolidBrush(RGB(0, 103, 192));
    FillRect(dc, &r, bg);
    DeleteObject(bg);
    HPEN pen = CreatePen(PS_SOLID, 7, RGB(255, 255, 255));
    HGDIOBJ oldPen = SelectObject(dc, pen);
    HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(NULL_BRUSH));
    Ellipse(dc, 24, 18, 104, 110);                      // head
    SelectObject(dc, GetStockObject(WHITE_BRUSH));
    Ellipse(dc, 44, 48, 56, 60);                        // eyes
    Ellipse(dc, 72, 48, 84, 60);
    SelectObject(dc, GetStockObject(NULL_BRUSH));
    Arc(dc, 44, 58, 84, 92, 44, 80, 84, 80);            // smile
    SelectObject(dc, oldBrush);
    SelectObject(dc, oldPen);
    DeleteObject(pen);
    SelectObject(dc, old);
    DeleteDC(dc);
    GdiFlush();
    DWORD* px = (DWORD*)bits;                           // GDI leaves alpha at 0: make opaque
    for (int i = 0; i < S * S; i++) px[i] |= 0xFF000000;
    return bmp;
}

// ---------------------------------------------------------------- fields

enum FieldId { FI_LOGO, FI_LABEL, FI_LARGE, FI_STATUS, FI_RETRY, FI_COUNT };

static const CREDENTIAL_PROVIDER_FIELD_DESCRIPTOR kFields[FI_COUNT] = {
    {FI_LOGO,   CPFT_TILE_IMAGE,   (LPWSTR)L"Face Login", kGuidProviderLogo},
    {FI_LABEL,  CPFT_SMALL_TEXT,   (LPWSTR)L"Face Login", kGuidProviderLabel},
    {FI_LARGE,  CPFT_LARGE_TEXT,   (LPWSTR)L"Face Login", GUID_NULL},
    {FI_STATUS, CPFT_SMALL_TEXT,   (LPWSTR)L"Status", GUID_NULL},
    {FI_RETRY,  CPFT_COMMAND_LINK, (LPWSTR)L"Try face again", GUID_NULL},
};
static const CREDENTIAL_PROVIDER_FIELD_STATE kFieldStates[FI_COUNT] = {
    CPFS_DISPLAY_IN_BOTH, CPFS_HIDDEN, CPFS_DISPLAY_IN_SELECTED_TILE,
    CPFS_DISPLAY_IN_SELECTED_TILE, CPFS_DISPLAY_IN_SELECTED_TILE,
};

// ---------------------------------------------------------------- background scan

#define WM_FACE_STATUS (WM_APP + 1)
#define WM_FACE_RESULT (WM_APP + 2)   // wParam: 1 = face OK, 0 = not, kResultRestart = see below
static const WPARAM kResultRestart = 2;  // the pre-started helper died just as "GO" was asked: start a fresh one
static const UINT_PTR kKeyTimer = 1;
static const UINT kKeyPollMs = 50;
static const DWORD kWakeGraceMs = 1500;   // input right after locking (letting go of Win+L) doesn't count

static DWORD LastInputTick() {
    LASTINPUTINFO li{sizeof(li)};
    return GetLastInputInfo(&li) ? li.dwTime : 0;
}

// Keys/buttons that count as "I'm here, scan my face". Shift is left out: it is the
// emergency skip key. Mouse movement doesn't count (a bumped mouse must not unlock).
static bool CountsAsWake(int vk) {
    switch (vk) {
    case VK_SHIFT: case VK_LSHIFT: case VK_RSHIFT: return false;
    default: return true;
    }
}

// The helper is started early (lock screen up) and waits with the camera OFF.
// "GO" is sent when the user presses a key, so then only the camera has to start.
enum : LONG { kIdle = 0, kGo = 1, kDiedIdle = 2 };

// Shared between the sign-in UI thread and one worker thread; ref-counted so a
// slow worker can never touch freed memory.
struct ScanCtx {
    LONG refs = 2;              // one for the provider, one for the worker thread
    volatile LONG state = kIdle;   // kIdle -> kGo (UI thread) or kIdle -> kDiedIdle (worker)
    bool restartOk = false;        // started early: may be replaced once if it dies as GO arrives
    volatile LONG heardAfterGo = 0;
    volatile LONG stop = 0;
    volatile LONG faceOk = 0;
    volatile LONG running = 1;
    HWND hwnd = nullptr;        // message window on the UI thread
    HANDLE handled = nullptr;   // UI thread processed the result
    ICredentialProviderEvents* events = nullptr;
    UINT_PTR adviseCtx = 0;
    wchar_t cmd[1024]{};
    wchar_t dir[MAX_PATH]{};

    void Release() {
        if (InterlockedDecrement(&refs) == 0) {
            if (events) events->Release();
            if (handled) CloseHandle(handled);
            delete this;
            DllRelease();
        }
    }
};

static void PostStatus(ScanCtx* c, const wchar_t* text) {
    size_t n = wcslen(text) + 1;
    wchar_t* copy = (wchar_t*)CoTaskMemAlloc(n * sizeof(wchar_t));
    if (!copy) return;
    StringCchCopyW(copy, n, text);
    if (!PostMessageW(c->hwnd, WM_FACE_STATUS, 0, (LPARAM)copy)) CoTaskMemFree(copy);
}

static void HandleLine(ScanCtx* c, char* line, bool goSent) {
    size_t len = strlen(line);
    while (len && (line[len - 1] == '\r' || line[len - 1] == ' ')) line[--len] = 0;
    if (goSent && strcmp(line, "READY") != 0) InterlockedExchange(&c->heardAfterGo, 1);
    if (strncmp(line, "STATUS:", 7) == 0) {
        if (c->state != kGo) return;   // still waiting for the user: keep "Press Enter..." on the tile
        wchar_t w[256];
        if (MultiByteToWideChar(CP_UTF8, 0, line + 7, -1, w, ARRAYSIZE(w)) > 0) PostStatus(c, w);
    } else if (strcmp(line, "RESULT:OK") == 0 && c->state == kGo) {   // can't pass before the camera is on
        InterlockedExchange(&c->faceOk, 1);
    }
}

static void RunHelper(ScanCtx* c) {
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE rd = nullptr, wr = nullptr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) { PostStatus(c, L"Face login unavailable"); return; }
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    HANDLE inRd = nullptr, inWr = nullptr;           // our "GO" goes down this one
    if (!CreatePipe(&inRd, &inWr, &sa, 0)) {
        CloseHandle(rd);
        CloseHandle(wr);
        PostStatus(c, L"Face login unavailable");
        return;
    }
    SetHandleInformation(inWr, HANDLE_FLAG_INHERIT, 0);

    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{};
        li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof(li));
    }
    STARTUPINFOW si{sizeof(si)};
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = wr;
    si.hStdError = wr;
    si.hStdInput = inRd;
    PROCESS_INFORMATION pi{};
    BOOL started = CreateProcessW(nullptr, c->cmd, nullptr, nullptr, TRUE,
                                  CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, c->dir, &si, &pi);
    CloseHandle(wr);
    CloseHandle(inRd);
    if (!started) {
        Log(L"helper start failed (%lu)", GetLastError());
        PostStatus(c, L"Face login unavailable - use your password");
        CloseHandle(rd);
        CloseHandle(inWr);
        if (job) CloseHandle(job);
        return;
    }
    if (job) AssignProcessToJobObject(job, pi.hProcess);
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);

    char line[1024];
    size_t used = 0;
    bool goSent = false;
    DWORD start = GetTickCount();
    for (;;) {
        if (c->stop || c->faceOk) break;             // face passed: no need to wait for the camera to switch off
        if (!goSent && c->state == kGo) {
            static const char kGoLine[] = "GO\n";
            DWORD w = 0;
            WriteFile(inWr, kGoLine, sizeof(kGoLine) - 1, &w, nullptr);   // if the helper is gone, the loop sees it exit
            goSent = true;
            start = GetTickCount();                  // the time limit counts from "GO", not from the lock screen
            Log(L"GO sent to the waiting helper");
        }
        if (goSent && GetTickCount() - start > kScanDeadlineMs) break;
        DWORD avail = 0;
        if (!PeekNamedPipe(rd, nullptr, 0, nullptr, &avail, nullptr)) break;   // helper exited
        if (avail == 0) {
            if (WaitForSingleObject(pi.hProcess, goSent ? 50 : 20) == WAIT_OBJECT_0) {
                if (!PeekNamedPipe(rd, nullptr, 0, nullptr, &avail, nullptr) || avail == 0) break;
            }
            continue;
        }
        char buf[512];
        DWORD got = 0;
        DWORD want = avail < sizeof(buf) ? avail : (DWORD)sizeof(buf);
        if (!ReadFile(rd, buf, want, &got, nullptr) || got == 0) break;
        for (DWORD i = 0; i < got; i++) {
            if (buf[i] == '\n') {
                line[used] = 0;
                HandleLine(c, line, goSent);
                used = 0;
            } else if (used < sizeof(line) - 1) {
                line[used++] = buf[i];
            }
        }
    }
    TerminateProcess(pi.hProcess, 1);            // releases the camera immediately
    CloseHandle(pi.hProcess);
    CloseHandle(rd);
    CloseHandle(inWr);
    if (job) CloseHandle(job);                   // kill-on-close takes any children with it
}

static DWORD WINAPI ScanThread(LPVOID p) {
    ScanCtx* c = (ScanCtx*)p;
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, (LPCWSTR)&ScanThread, &self);

    RunHelper(c);
    bool ok = c->faceOk != 0 && !c->stop;
    // Helper ended before the user asked for a scan (crash, no profile, ...): say nothing,
    // the next key press starts a fresh one. If "GO" was asked at that very moment, ask
    // the UI thread to start a fresh one now.
    LONG prev = InterlockedCompareExchange(&c->state, kDiedIdle, kIdle);
    if (prev == kIdle) {
        Log(L"Waiting helper ended before a key press");
    } else if (!c->stop && !ok && c->restartOk && !c->heardAfterGo) {
        Log(L"Waiting helper gave no answer after GO - starting a fresh one");
        InterlockedExchange(&c->state, kDiedIdle);   // lets StartScan replace this one
        PostMessageW(c->hwnd, WM_FACE_RESULT, kResultRestart, 0);
    } else if (!c->stop) {
        PostMessageW(c->hwnd, WM_FACE_RESULT, ok, 0);
        // Normally the UI thread handles the result. If its message loop doesn't
        // reach our window, fall back to telling LogonUI directly (allowed from any
        // thread, as in Microsoft's hardware-event sample).
        if (ok && WaitForSingleObject(c->handled, 2000) == WAIT_TIMEOUT && !c->stop && c->events)
            c->events->CredentialsChanged(c->adviseCtx);
    }
    InterlockedExchange(&c->running, 0);
    c->Release();
    if (self) FreeLibraryAndExitThread(self, 0);
    return 0;
}

// ---------------------------------------------------------------- credential (the tile)

class Provider;

class Credential final : public ICredentialProviderCredential2 {
public:
    Credential(Provider* prov, CREDENTIAL_PROVIDER_USAGE_SCENARIO cpus) : _prov(prov), _cpus(cpus) {
        DllAddRef();
        StringCchCopyW(_status, ARRAYSIZE(_status), L"Starting camera...");
    }
    void SetStatus(PCWSTR text) {
        StringCchCopyW(_status, ARRAYSIZE(_status), text);
        if (_events) _events->SetFieldString(this, FI_STATUS, _status);
    }

    // IUnknown
    IFACEMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&_refs); }
    IFACEMETHODIMP_(ULONG) Release() override {
        LONG r = InterlockedDecrement(&_refs);
        if (!r) delete this;
        return r;
    }
    IFACEMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, __uuidof(ICredentialProviderCredential)) ||
            IsEqualIID(riid, __uuidof(ICredentialProviderCredential2))) {
            *ppv = static_cast<ICredentialProviderCredential2*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    // ICredentialProviderCredential
    IFACEMETHODIMP Advise(ICredentialProviderCredentialEvents* ev) override {
        if (_events) _events->Release();
        _events = ev;
        if (_events) _events->AddRef();
        return S_OK;
    }
    IFACEMETHODIMP UnAdvise() override {
        if (_events) _events->Release();
        _events = nullptr;
        return S_OK;
    }
    IFACEMETHODIMP SetSelected(BOOL* autoLogon) override;
    IFACEMETHODIMP SetDeselected() override { return S_OK; }
    IFACEMETHODIMP GetFieldState(DWORD id, CREDENTIAL_PROVIDER_FIELD_STATE* s,
                                 CREDENTIAL_PROVIDER_FIELD_INTERACTIVE_STATE* is) override {
        if (id >= FI_COUNT || !s || !is) return E_INVALIDARG;
        *s = kFieldStates[id];
        *is = CPFIS_NONE;
        return S_OK;
    }
    IFACEMETHODIMP GetStringValue(DWORD id, LPWSTR* out) override {
        if (!out) return E_INVALIDARG;
        if (id == FI_STATUS) return SHStrDupW(_status, out);
        if (id < FI_COUNT && kFields[id].cpft != CPFT_TILE_IMAGE) return SHStrDupW(kFields[id].pszLabel, out);
        return E_INVALIDARG;
    }
    IFACEMETHODIMP GetBitmapValue(DWORD id, HBITMAP* out) override {
        if (id != FI_LOGO || !out) return E_INVALIDARG;
        *out = MakeLogo();
        return *out ? S_OK : E_FAIL;
    }
    IFACEMETHODIMP GetCheckboxValue(DWORD, BOOL*, LPWSTR*) override { return E_NOTIMPL; }
    IFACEMETHODIMP GetSubmitButtonValue(DWORD, DWORD*) override { return E_NOTIMPL; }
    IFACEMETHODIMP GetComboBoxValueCount(DWORD, DWORD*, DWORD*) override { return E_NOTIMPL; }
    IFACEMETHODIMP GetComboBoxValueAt(DWORD, DWORD, LPWSTR*) override { return E_NOTIMPL; }
    IFACEMETHODIMP SetStringValue(DWORD, LPCWSTR) override { return E_NOTIMPL; }
    IFACEMETHODIMP SetCheckboxValue(DWORD, BOOL) override { return E_NOTIMPL; }
    IFACEMETHODIMP SetComboBoxSelectedValue(DWORD, DWORD) override { return E_NOTIMPL; }
    IFACEMETHODIMP CommandLinkClicked(DWORD id) override;
    IFACEMETHODIMP GetSerialization(CREDENTIAL_PROVIDER_GET_SERIALIZATION_RESPONSE* resp,
                                    CREDENTIAL_PROVIDER_CREDENTIAL_SERIALIZATION* cs,
                                    LPWSTR* statusText, CREDENTIAL_PROVIDER_STATUS_ICON* icon) override;
    IFACEMETHODIMP ReportResult(NTSTATUS st, NTSTATUS, LPWSTR* statusText,
                                CREDENTIAL_PROVIDER_STATUS_ICON* icon) override {
        if (statusText) *statusText = nullptr;
        if (icon) *icon = CPSI_NONE;
        if (st == 0) {
            RegSetDword(L"StartCount", 0);
        } else {
            Log(L"Windows rejected the saved password (0x%08lx)", (unsigned long)st);
            SetStatus(L"Saved password is out of date. Use your password, then open Face Login Setup.");
        }
        return S_OK;
    }

    // ICredentialProviderCredential2
    IFACEMETHODIMP GetUserSid(LPWSTR* sid) override {
        wchar_t buf[256];
        if (!sid) return E_INVALIDARG;
        *sid = nullptr;
        if (!RegGetStr(L"UserSid", buf, ARRAYSIZE(buf))) return S_FALSE;   // "Other user" tile
        return SHStrDupW(buf, sid);
    }

private:
    ~Credential() {
        if (_events) _events->Release();
        DllRelease();
    }
    LONG _refs = 1;
    Provider* _prov;
    CREDENTIAL_PROVIDER_USAGE_SCENARIO _cpus;
    ICredentialProviderCredentialEvents* _events = nullptr;
    wchar_t _status[200];
};

// ---------------------------------------------------------------- provider

static const wchar_t kWndClass[] = L"FaceLoginProviderMsgWindow";

class Provider final : public ICredentialProvider, public ICredentialProviderSetUserArray {
public:
    Provider() { DllAddRef(); }

    bool FaceOk() const { return _scan && _scan->faceOk; }
    void ConsumeFaceOk() { if (_scan) InterlockedExchange(&_scan->faceOk, 0); }
    CREDENTIAL_PROVIDER_USAGE_SCENARIO Scenario() const { return _cpus; }

    // Start the helper. go=false: it loads everything and waits with the camera OFF until
    // Go() (used while the lock screen is up). go=true: scan right away.
    void StartScan(bool go) {
        if (!_hwnd) return;
        if (_scan && _scan->running && _scan->state != kDiedIdle) return;
        StopScan();
        ScanCtx* c = new (std::nothrow) ScanCtx();
        if (!c) return;
        c->state = go ? kGo : kIdle;
        c->restartOk = !go;
        DllAddRef();
        c->hwnd = _hwnd;
        c->handled = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        c->events = _events;
        if (c->events) c->events->AddRef();
        c->adviseCtx = _adviseCtx;
        if (!HelperCommand(c->cmd, ARRAYSIZE(c->cmd), c->dir, ARRAYSIZE(c->dir))) {
            if (_cred) _cred->SetStatus(L"Face login is not installed correctly - use your password");
            c->refs = 1;
            c->Release();
            return;
        }
        _thread = CreateThread(nullptr, 0, ScanThread, c, 0, nullptr);
        if (!_thread) {
            c->refs = 1;
            c->Release();
            return;
        }
        _scan = c;
        if (go && _cred) _cred->SetStatus(L"Starting camera...");
    }

    // The user wants to sign in: tell the waiting helper to turn the camera on, or start one.
    void Go() {
        if (_scan && _scan->running) {
            LONG prev = InterlockedCompareExchange(&_scan->state, kGo, kIdle);
            if (prev == kIdle) {
                if (_cred) _cred->SetStatus(L"Starting camera...");
                return;                               // pre-started helper: only the camera is left
            }
            if (prev == kGo) return;                  // already scanning
        }
        StartScan(true);
    }

    bool Waiting() const { return _waiting; }

    void BeginWaitForKey() {
        for (int vk = 1; vk < 256; vk++) _held[vk] = (GetAsyncKeyState(vk) & 0x8000) != 0;
        _waiting = true;
        _sawOtherFg = false;
        _lastFgPid = 0;
        _waitStart = GetTickCount();
        _baseInput = LastInputTick();
        Log(L"Waiting for the user (lock screen up, camera off)");
        SetTimer(_hwnd, kKeyTimer, kKeyPollMs, nullptr);
        if (_cred) _cred->SetStatus(L"Press Enter to sign in with your face");
        StartScan(false);   // get the helper ready now (camera stays off) so a key press only has to start the camera
        PollKeys();
    }

    void EndWaitForKey() {
        if (!_waiting) return;
        _waiting = false;
        if (_hwnd) KillTimer(_hwnd, kKeyTimer);
    }

    // The lock-screen picture (LockApp) is a separate program in front of the sign-in
    // screen, and Windows hides its key presses from us. So the main signal is: the
    // sign-in screen (our process, LogonUI) comes to the front after something else was
    // in front = the user pressed Enter / swiped and the picture went up.
    // A fresh key press or click while we are in front also counts.
    void PollKeys() {
        if (!_waiting) return;
        // Main signal: the session's "last input" clock. Unlike key states, it also counts the
        // Enter / click / mouse move on the lock-screen picture (Windows hides those keys from us).
        DWORD input = LastInputTick();
        if (input != _baseInput) {
            if (GetTickCount() - _waitStart < kWakeGraceMs) {
                _baseInput = input;                 // still letting go of Win+L: ignore
            } else {
                Log(L"User input on the lock screen - starting face scan");
                EndWaitForKey();
                Go();
                return;
            }
        }
        DWORD fgPid = 0;
        if (HWND fg = GetForegroundWindow()) GetWindowThreadProcessId(fg, &fgPid);
        if (fgPid != _lastFgPid) {
            _lastFgPid = fgPid;
            LogForeground(fgPid);
        }
        if (fgPid && fgPid != GetCurrentProcessId()) {
            _sawOtherFg = true;                     // lock screen picture is up
        } else if (fgPid == GetCurrentProcessId() && _sawOtherFg) {
            Log(L"Lock screen dismissed - starting face scan");
            EndWaitForKey();
            Go();
            return;
        }
        for (int vk = 1; vk < 256; vk++) {
            SHORT st = GetAsyncKeyState(vk);
            bool down = (st & 0x8000) != 0;
            bool tapped = (st & 1) != 0;          // pressed and released between two polls
            bool grace = GetTickCount() - _waitStart < kWakeGraceMs;   // letting go of Win+L
            if ((down || tapped) && !_held[vk] && !grace && CountsAsWake(vk)) {
                Log(L"Key 0x%02x pressed - starting face scan", vk);
                EndWaitForKey();
                Go();
                return;
            }
            _held[vk] = down;
        }
    }

    static void LogForeground(DWORD pid) {
        wchar_t name[MAX_PATH] = L"(none)";
        if (pid) {
            if (HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
                DWORD n = MAX_PATH;
                if (QueryFullProcessImageNameW(h, 0, name, &n)) PathStripPathW(name);
                CloseHandle(h);
            }
        }
        Log(L"Foreground: %s (pid %lu)%s", name, pid, pid == GetCurrentProcessId() ? L" = sign-in screen" : L"");
    }

    void StopScan() {
        if (_scan) {
            InterlockedExchange(&_scan->stop, 1);
            _scan->Release();
            _scan = nullptr;
        }
        if (_thread) {
            WaitForSingleObject(_thread, 3000);   // worker polls every 50 ms
            CloseHandle(_thread);
            _thread = nullptr;
        }
    }

    void OnStatus(PCWSTR text) { if (_cred) _cred->SetStatus(text); }

    void OnResult(bool ok) {
        if (_scan) SetEvent(_scan->handled);
        if (ok) {
            if (_cred) _cred->SetStatus(L"Recognised - signing in...");
            if (_events) _events->CredentialsChanged(_adviseCtx);
        } else if (_cred) {
            _cred->SetStatus(L"Not recognised. Click \"Try face again\" or use your password.");
        }
    }

    // IUnknown
    IFACEMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&_refs); }
    IFACEMETHODIMP_(ULONG) Release() override {
        LONG r = InterlockedDecrement(&_refs);
        if (!r) delete this;
        return r;
    }
    IFACEMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, __uuidof(ICredentialProvider))) {
            *ppv = static_cast<ICredentialProvider*>(this);
        } else if (IsEqualIID(riid, __uuidof(ICredentialProviderSetUserArray))) {
            *ppv = static_cast<ICredentialProviderSetUserArray*>(this);
        } else {
            *ppv = nullptr;
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }

    // ICredentialProvider
    IFACEMETHODIMP SetUsageScenario(CREDENTIAL_PROVIDER_USAGE_SCENARIO cpus, DWORD) override {
        if (cpus != CPUS_LOGON && cpus != CPUS_UNLOCK_WORKSTATION) return E_NOTIMPL;
        if (RegGetDword(L"Enabled", 0) != 1) return E_NOTIMPL;
        if (GetAsyncKeyState(VK_SHIFT) & 0x8000) {                       // emergency skip
            Log(L"Shift held - face login skipped for this screen");
            return E_NOTIMPL;
        }
        DWORD starts = RegGetDword(L"StartCount", 0);
        if (starts >= kMaxStartsWithoutSignIn) {                          // crash-loop protection
            RegSetDword(L"Enabled", 0);
            RegSetDword(L"AutoDisabled", 1);
            Log(L"Auto-disabled: loaded %lu times without a successful sign-in", starts);
            return E_NOTIMPL;
        }
        wchar_t tmp[MAX_PATH], dir[MAX_PATH], sid[256];
        if (!CredentialFile(tmp, MAX_PATH) || !HelperCommand(tmp, MAX_PATH, dir, MAX_PATH) ||
            !RegGetStr(L"UserSid", sid, ARRAYSIZE(sid))) {
            Log(L"Not configured (missing credential, helper or user) - tile hidden");
            return E_NOTIMPL;
        }
        RegSetDword(L"StartCount", starts + 1);
        _cpus = cpus;
        if (_cred) _cred->Release();
        _cred = new (std::nothrow) Credential(this, cpus);
        return _cred ? S_OK : E_OUTOFMEMORY;
    }
    IFACEMETHODIMP SetSerialization(const CREDENTIAL_PROVIDER_CREDENTIAL_SERIALIZATION*) override { return E_NOTIMPL; }
    IFACEMETHODIMP Advise(ICredentialProviderEvents* ev, UINT_PTR ctx) override {
        if (_events) _events->Release();
        _events = ev;
        if (_events) _events->AddRef();
        _adviseCtx = ctx;
        CreateMsgWindow();
        if (RegGetDword(L"WaitForKey", 1) == 1 && _hwnd) {
            BeginWaitForKey();   // camera stays off until you press a key or click
        } else {
            Go();         // start right away: face and password work in parallel
        }
        return S_OK;
    }
    IFACEMETHODIMP UnAdvise() override {
        StopScan();
        DestroyMsgWindow();
        if (_events) _events->Release();
        _events = nullptr;
        return S_OK;
    }
    IFACEMETHODIMP GetFieldDescriptorCount(DWORD* n) override {
        if (!n) return E_INVALIDARG;
        *n = FI_COUNT;
        return S_OK;
    }
    IFACEMETHODIMP GetFieldDescriptorAt(DWORD i, CREDENTIAL_PROVIDER_FIELD_DESCRIPTOR** out) override {
        if (i >= FI_COUNT || !out) return E_INVALIDARG;
        auto* d = (CREDENTIAL_PROVIDER_FIELD_DESCRIPTOR*)CoTaskMemAlloc(sizeof(**out));
        if (!d) return E_OUTOFMEMORY;
        *d = kFields[i];
        if (FAILED(SHStrDupW(kFields[i].pszLabel, &d->pszLabel))) {
            CoTaskMemFree(d);
            return E_OUTOFMEMORY;
        }
        *out = d;
        return S_OK;
    }
    IFACEMETHODIMP GetCredentialCount(DWORD* count, DWORD* def, BOOL* autoLogon) override {
        if (!count || !def || !autoLogon) return E_INVALIDARG;
        *count = _cred ? 1 : 0;
        bool ok = _cred && FaceOk();
        *def = ok ? 0 : CREDENTIAL_PROVIDER_NO_DEFAULT;
        *autoLogon = ok ? TRUE : FALSE;                   // face passed -> sign in now
        return S_OK;
    }
    IFACEMETHODIMP GetCredentialAt(DWORD i, ICredentialProviderCredential** out) override {
        if (i != 0 || !out || !_cred) return E_INVALIDARG;
        return _cred->QueryInterface(__uuidof(ICredentialProviderCredential), (void**)out);
    }

    // ICredentialProviderSetUserArray (makes this a per-user "sign-in option")
    IFACEMETHODIMP SetUserArray(ICredentialProviderUserArray*) override { return S_OK; }

private:
    ~Provider() {
        StopScan();
        DestroyMsgWindow();
        if (_events) _events->Release();
        if (_cred) _cred->Release();
        DllRelease();
    }

    static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
        auto* self = (Provider*)GetWindowLongPtrW(h, GWLP_USERDATA);
        if (m == WM_FACE_STATUS) {
            if (self) self->OnStatus((PCWSTR)l);
            CoTaskMemFree((void*)l);
            return 0;
        }
        if (m == WM_FACE_RESULT) {
            if (self && w == kResultRestart) self->StartScan(true);
            else if (self) self->OnResult(w != 0);
            return 0;
        }
        if (m == WM_TIMER && w == kKeyTimer) {
            if (self) self->PollKeys();
            return 0;
        }
        return DefWindowProcW(h, m, w, l);
    }
    void CreateMsgWindow() {
        if (_hwnd) return;
        WNDCLASSEXW wc{sizeof(wc)};
        wc.lpfnWndProc = WndProc;
        wc.hInstance = g_hinst;
        wc.lpszClassName = kWndClass;
        RegisterClassExW(&wc);   // fails harmlessly if already registered
        _hwnd = CreateWindowExW(0, kWndClass, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, g_hinst, nullptr);
        if (_hwnd) SetWindowLongPtrW(_hwnd, GWLP_USERDATA, (LONG_PTR)this);
    }
    void DestroyMsgWindow() {
        EndWaitForKey();
        if (!_hwnd) return;
        SetWindowLongPtrW(_hwnd, GWLP_USERDATA, 0);
        MSG msg;   // free any status strings still queued
        while (PeekMessageW(&msg, _hwnd, WM_FACE_STATUS, WM_FACE_STATUS, PM_REMOVE)) CoTaskMemFree((void*)msg.lParam);
        DestroyWindow(_hwnd);
        _hwnd = nullptr;
    }

    LONG _refs = 1;
    CREDENTIAL_PROVIDER_USAGE_SCENARIO _cpus = CPUS_INVALID;
    Credential* _cred = nullptr;
    ICredentialProviderEvents* _events = nullptr;
    UINT_PTR _adviseCtx = 0;
    HWND _hwnd = nullptr;
    ScanCtx* _scan = nullptr;
    HANDLE _thread = nullptr;
    bool _waiting = false;
    bool _sawOtherFg = false;
    DWORD _lastFgPid = 0;
    DWORD _waitStart = 0;
    DWORD _baseInput = 0;
    bool _held[256] = {};
};

// ---------------------------------------------------------------- credential methods needing Provider

IFACEMETHODIMP Credential::SetSelected(BOOL* autoLogon) {
    if (!autoLogon) return E_INVALIDARG;
    *autoLogon = _prov->FaceOk() ? TRUE : FALSE;
    // Windows may select the tile while the lock screen is still showing: while waiting
    // for a key press, don't start the camera here.
    if (!_prov->FaceOk() && !_prov->Waiting()) _prov->Go();   // no-op if already scanning
    return S_OK;
}

IFACEMETHODIMP Credential::CommandLinkClicked(DWORD id) {
    if (id != FI_RETRY) return E_INVALIDARG;
    _prov->EndWaitForKey();
    _prov->Go();
    return S_OK;
}

IFACEMETHODIMP Credential::GetSerialization(CREDENTIAL_PROVIDER_GET_SERIALIZATION_RESPONSE* resp,
                                            CREDENTIAL_PROVIDER_CREDENTIAL_SERIALIZATION* cs,
                                            LPWSTR* statusText, CREDENTIAL_PROVIDER_STATUS_ICON* icon) {
    if (!resp || !cs || !statusText || !icon) return E_INVALIDARG;
    *statusText = nullptr;
    *icon = CPSI_NONE;
    *resp = CPGSR_NO_CREDENTIAL_NOT_FINISHED;
    ZeroMemory(cs, sizeof(*cs));

    if (!_prov->FaceOk()) {
        SHStrDupW(L"Look at the camera, or use your password.", statusText);
        return S_OK;
    }
    _prov->ConsumeFaceOk();   // one face check = one sign-in attempt

    wchar_t user[256], domain[256], pwd[512];
    if (!RegGetStr(L"UserName", user, ARRAYSIZE(user)) || !RegGetStr(L"Domain", domain, ARRAYSIZE(domain)) ||
        !LoadPassword(pwd, ARRAYSIZE(pwd))) {
        Log(L"Could not read saved sign-in details");
        SHStrDupW(L"Face recognised, but saved sign-in details are missing. Use your password.", statusText);
        *icon = CPSI_WARNING;
        return S_OK;
    }
    BYTE* blob = nullptr;
    DWORD cb = 0;
    ULONG pkg = 0;
    HRESULT hr = PackLogon(_cpus, domain, user, pwd, &blob, &cb);
    SecureZeroMemory(pwd, sizeof(pwd));
    if (SUCCEEDED(hr)) hr = NegotiatePackage(&pkg);
    if (FAILED(hr)) {
        if (blob) { SecureZeroMemory(blob, cb); CoTaskMemFree(blob); }
        Log(L"Packing credentials failed 0x%08lx", (unsigned long)hr);
        return hr;
    }
    cs->ulAuthenticationPackage = pkg;
    cs->clsidCredentialProvider = CLSID_FaceLoginProvider;
    cs->cbSerialization = cb;
    cs->rgbSerialization = blob;
    *resp = CPGSR_RETURN_CREDENTIAL_FINISHED;
    Log(L"Face recognised - credentials handed to Windows");
    return S_OK;
}

// ---------------------------------------------------------------- COM plumbing

class ClassFactory final : public IClassFactory {
public:
    IFACEMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&_refs); }
    IFACEMETHODIMP_(ULONG) Release() override {
        LONG r = InterlockedDecrement(&_refs);
        if (!r) delete this;
        return r;
    }
    IFACEMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IClassFactory)) {
            *ppv = static_cast<IClassFactory*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    IFACEMETHODIMP CreateInstance(IUnknown* outer, REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (outer) return CLASS_E_NOAGGREGATION;
        Provider* p = new (std::nothrow) Provider();
        if (!p) return E_OUTOFMEMORY;
        HRESULT hr = p->QueryInterface(riid, ppv);
        p->Release();
        return hr;
    }
    IFACEMETHODIMP LockServer(BOOL lock) override {
        lock ? DllAddRef() : DllRelease();
        return S_OK;
    }
private:
    LONG _refs = 1;
};

extern "C" {

BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_hinst = h;
        DisableThreadLibraryCalls(h);
    }
    return TRUE;
}

STDAPI DllCanUnloadNow() { return g_dllRefs > 0 ? S_FALSE : S_OK; }

STDAPI DllGetClassObject(REFCLSID clsid, REFIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    if (!IsEqualCLSID(clsid, CLSID_FaceLoginProvider)) return CLASS_E_CLASSNOTAVAILABLE;
    ClassFactory* f = new (std::nothrow) ClassFactory();
    if (!f) return E_OUTOFMEMORY;
    HRESULT hr = f->QueryInterface(riid, ppv);
    f->Release();
    return hr;
}

}  // extern "C"
