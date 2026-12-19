// Test harness: drives the TEST build of the provider DLL exactly like LogonUI would,
// without registering anything in Windows. It never signs in: it only checks that the
// packed credential the tile would hand to Windows looks right.
//
//   harness.exe <path\FaceLoginCP_test.dll> [logon|unlock] [timeout_s] [press_key_after_s]
//   press_key_after_s: simulate the user pressing a key (F24, does nothing) after that many
//   seconds, to test "wait for a key press before scanning".
//   5th arg "fg": instead of a key, bring a harness window to the front (like the sign-in
//   screen coming forward when the lock-screen picture goes up).
#ifndef UNICODE
#define UNICODE
#endif
#define _WIN32_WINNT 0x0A00
#define NTDDI_VERSION 0x0A000000
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <ntsecapi.h>
#include <credentialprovider.h>
#include <stdio.h>

static const CLSID CLSID_FaceLoginProvider =
    {0x7e773ab7, 0x4af8, 0x4fcf, {0xb1, 0xcd, 0x60, 0xe9, 0x26, 0xaf, 0x39, 0xad}};

static volatile LONG g_changed = 0;

struct Events : ICredentialProviderEvents, ICredentialProviderCredentialEvents {
    IFACEMETHODIMP_(ULONG) AddRef() override { return 2; }
    IFACEMETHODIMP_(ULONG) Release() override { return 1; }
    IFACEMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, __uuidof(ICredentialProviderEvents)))
            *ppv = static_cast<ICredentialProviderEvents*>(this);
        else if (IsEqualIID(riid, __uuidof(ICredentialProviderCredentialEvents)))
            *ppv = static_cast<ICredentialProviderCredentialEvents*>(this);
        else { *ppv = nullptr; return E_NOINTERFACE; }
        return S_OK;
    }
    IFACEMETHODIMP CredentialsChanged(UINT_PTR ctx) override {
        printf("  [event] CredentialsChanged(ctx=%llu) on thread %lu\n", (unsigned long long)ctx, GetCurrentThreadId());
        InterlockedExchange(&g_changed, 1);
        return S_OK;
    }
    IFACEMETHODIMP SetFieldState(ICredentialProviderCredential*, DWORD, CREDENTIAL_PROVIDER_FIELD_STATE) override { return S_OK; }
    IFACEMETHODIMP SetFieldInteractiveState(ICredentialProviderCredential*, DWORD, CREDENTIAL_PROVIDER_FIELD_INTERACTIVE_STATE) override { return S_OK; }
    IFACEMETHODIMP SetFieldString(ICredentialProviderCredential*, DWORD id, LPCWSTR s) override {
        printf("  [tile] field %lu = \"%ls\"\n", id, s);
        return S_OK;
    }
    IFACEMETHODIMP SetFieldCheckbox(ICredentialProviderCredential*, DWORD, BOOL, LPCWSTR) override { return S_OK; }
    IFACEMETHODIMP SetFieldBitmap(ICredentialProviderCredential*, DWORD, HBITMAP) override { return S_OK; }
    IFACEMETHODIMP SetFieldComboBoxSelectedItem(ICredentialProviderCredential*, DWORD, DWORD) override { return S_OK; }
    IFACEMETHODIMP DeleteFieldComboBoxItem(ICredentialProviderCredential*, DWORD, DWORD) override { return S_OK; }
    IFACEMETHODIMP AppendFieldComboBoxItem(ICredentialProviderCredential*, DWORD, LPCWSTR) override { return S_OK; }
    IFACEMETHODIMP SetFieldSubmitButton(ICredentialProviderCredential*, DWORD, DWORD) override { return S_OK; }
    IFACEMETHODIMP OnCreatingWindow(HWND* h) override { *h = nullptr; return E_NOTIMPL; }
};

static int fail(const char* what, HRESULT hr) {
    printf("FAIL: %s (0x%08lx)\n", what, (unsigned long)hr);
    return 1;
}

int wmain(int argc, wchar_t** argv) {
    if (argc < 2) { printf("usage: harness <dll> [logon|unlock] [timeout_s]\n"); return 2; }
    CREDENTIAL_PROVIDER_USAGE_SCENARIO cpus =
        (argc > 2 && wcscmp(argv[2], L"unlock") == 0) ? CPUS_UNLOCK_WORKSTATION : CPUS_LOGON;
    DWORD timeoutMs = (argc > 3 ? _wtoi(argv[3]) : 45) * 1000;
    int keyAfterMs = argc > 4 ? _wtoi(argv[4]) * 1000 : -1;
    bool fgMode = argc > 5 && argv[5][0] == L'f';

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    HMODULE dll = LoadLibraryW(argv[1]);
    if (!dll) return fail("LoadLibrary", HRESULT_FROM_WIN32(GetLastError()));
    auto getClass = (HRESULT(WINAPI*)(REFCLSID, REFIID, void**))GetProcAddress(dll, "DllGetClassObject");
    auto canUnload = (HRESULT(WINAPI*)())GetProcAddress(dll, "DllCanUnloadNow");
    if (!getClass || !canUnload) return fail("exports missing", E_FAIL);

    IClassFactory* cf = nullptr;
    HRESULT hr = getClass(CLSID_FaceLoginProvider, IID_IClassFactory, (void**)&cf);
    if (FAILED(hr)) return fail("DllGetClassObject", hr);
    ICredentialProvider* prov = nullptr;
    hr = cf->CreateInstance(nullptr, __uuidof(ICredentialProvider), (void**)&prov);
    cf->Release();
    if (FAILED(hr)) return fail("CreateInstance", hr);

    hr = prov->SetUsageScenario(cpus, 0);
    printf("SetUsageScenario(%s) -> 0x%08lx%s\n", cpus == CPUS_LOGON ? "logon" : "unlock", (unsigned long)hr,
           hr == E_NOTIMPL ? "  (tile hidden: disabled / shift / not configured / auto-disabled)" : "");
    if (FAILED(hr)) { prov->Release(); return hr == E_NOTIMPL ? 3 : 1; }

    ICredentialProviderSetUserArray* sua = nullptr;
    printf("SetUserArray supported: %s\n",
           SUCCEEDED(prov->QueryInterface(__uuidof(ICredentialProviderSetUserArray), (void**)&sua)) ? "yes" : "no");
    if (sua) sua->Release();

    DWORD nf = 0;
    prov->GetFieldDescriptorCount(&nf);
    for (DWORD i = 0; i < nf; i++) {
        CREDENTIAL_PROVIDER_FIELD_DESCRIPTOR* d = nullptr;
        if (SUCCEEDED(prov->GetFieldDescriptorAt(i, &d))) {
            printf("field %lu type %d \"%ls\"\n", d->dwFieldID, d->cpft, d->pszLabel);
            CoTaskMemFree(d->pszLabel);
            CoTaskMemFree(d);
        }
    }

    Events ev;
    hr = prov->Advise(&ev, 42);
    if (FAILED(hr)) return fail("Advise", hr);

    DWORD count = 0, def = 0;
    BOOL autoLogon = FALSE;
    prov->GetCredentialCount(&count, &def, &autoLogon);
    printf("GetCredentialCount: count=%lu default=%ld auto=%d\n", count, (long)def, autoLogon);
    ICredentialProviderCredential* cred = nullptr;
    hr = prov->GetCredentialAt(0, &cred);
    if (FAILED(hr)) return fail("GetCredentialAt", hr);
    cred->Advise(&ev);

    ICredentialProviderCredential2* cred2 = nullptr;
    if (SUCCEEDED(cred->QueryInterface(__uuidof(ICredentialProviderCredential2), (void**)&cred2))) {
        LPWSTR sid = nullptr;
        cred2->GetUserSid(&sid);
        printf("GetUserSid: %ls\n", sid ? sid : L"(none)");
        CoTaskMemFree(sid);
        cred2->Release();
    }
    HBITMAP bmp = nullptr;
    printf("GetBitmapValue(logo): %s\n", SUCCEEDED(cred->GetBitmapValue(0, &bmp)) && bmp ? "ok" : "FAILED");
    if (bmp) DeleteObject(bmp);

    printf("Waiting up to %lus for the face check (pumping messages like LogonUI)...\n", timeoutMs / 1000);
    DWORD start = GetTickCount();
    MSG msg;
    while (!g_changed && GetTickCount() - start < timeoutMs) {
        if (keyAfterMs >= 0 && GetTickCount() - start >= (DWORD)keyAfterMs) {
            keyAfterMs = -1;
            if (fgMode) {
                printf("  [harness] bringing a window to the front at %.1fs\n", (GetTickCount() - start) / 1000.0);
                HWND w = CreateWindowExW(WS_EX_TOPMOST, L"STATIC", L"harness sign-in screen", WS_POPUP | WS_VISIBLE,
                                         0, 0, 200, 60, nullptr, nullptr, nullptr, nullptr);
                INPUT alt[2] = {};   // the usual trick so Windows allows the foreground change
                alt[0].type = alt[1].type = INPUT_KEYBOARD;
                alt[0].ki.wVk = alt[1].ki.wVk = VK_MENU;
                alt[1].ki.dwFlags = KEYEVENTF_KEYUP;
                SendInput(2, alt, sizeof(INPUT));
                SetForegroundWindow(w);
                DWORD pid = 0;
                GetWindowThreadProcessId(GetForegroundWindow(), &pid);
                printf("  [harness] foreground is now %s\n", pid == GetCurrentProcessId() ? "the harness" : "something else");
                continue;
            }
            printf("  [harness] simulating a key press (F24) at %.1fs\n", (GetTickCount() - start) / 1000.0);
            INPUT in[2] = {};
            in[0].type = in[1].type = INPUT_KEYBOARD;
            in[0].ki.wVk = in[1].ki.wVk = VK_F24;
            in[1].ki.dwFlags = KEYEVENTF_KEYUP;
            SendInput(1, &in[0], sizeof(INPUT));
            Sleep(30);
            SendInput(1, &in[1], sizeof(INPUT));
        }
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 50, QS_ALLINPUT);
    }

    prov->GetCredentialCount(&count, &def, &autoLogon);
    printf("GetCredentialCount: count=%lu default=%ld auto=%d\n", count, (long)def, autoLogon);

    CREDENTIAL_PROVIDER_GET_SERIALIZATION_RESPONSE resp;
    CREDENTIAL_PROVIDER_CREDENTIAL_SERIALIZATION cs{};
    LPWSTR status = nullptr;
    CREDENTIAL_PROVIDER_STATUS_ICON icon;
    hr = cred->GetSerialization(&resp, &cs, &status, &icon);
    printf("GetSerialization -> hr=0x%08lx response=%d status=\"%ls\"\n", (unsigned long)hr, resp,
           status ? status : L"");
    CoTaskMemFree(status);
    int rc = 4;
    if (SUCCEEDED(hr) && resp == CPGSR_RETURN_CREDENTIAL_FINISHED && cs.rgbSerialization) {
        auto* k = (KERB_INTERACTIVE_UNLOCK_LOGON*)cs.rgbSerialization;
        auto str = [&](UNICODE_STRING& u) { return (wchar_t*)(cs.rgbSerialization + (ULONG_PTR)u.Buffer); };
        printf("  packed credential: %lu bytes, package=%lu, type=%d (2=interactive, 7=unlock)\n",
               cs.cbSerialization, cs.ulAuthenticationPackage, k->Logon.MessageType);
        printf("  domain=\"%.*ls\" user=\"%.*ls\" password=<%u chars, not shown>\n",
               k->Logon.LogonDomainName.Length / 2, str(k->Logon.LogonDomainName),
               k->Logon.UserName.Length / 2, str(k->Logon.UserName), k->Logon.Password.Length / 2);
        bool ok = IsEqualCLSID(cs.clsidCredentialProvider, CLSID_FaceLoginProvider) &&
                  (ULONG_PTR)k->Logon.Password.Buffer + k->Logon.Password.Length <= cs.cbSerialization;
        SecureZeroMemory(cs.rgbSerialization, cs.cbSerialization);
        CoTaskMemFree(cs.rgbSerialization);
        rc = ok ? 0 : 1;
        printf(ok ? "PASS: tile would sign in with face\n" : "FAIL: bad serialization layout\n");
        LPWSTR rs = nullptr;
        cred->ReportResult(0, 0, &rs, &icon);
    } else {
        printf("NO SIGN-IN: face not verified (password option unaffected)\n");
    }

    cred->UnAdvise();
    cred->Release();
    prov->UnAdvise();
    prov->Release();
    Sleep(100);
    printf("DllCanUnloadNow -> %s\n", canUnload() == S_OK ? "S_OK (no leaks)" : "S_FALSE (objects alive)");
    FreeLibrary(dll);
    CoUninitialize();
    return rc;
}
