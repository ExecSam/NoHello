// NoHello testhost: drives the credential provider like LogonUI would, without registration.
//
//   testhost.exe <path\to\NoHelloCP_test.dll> <path\to\test.ini> [cycles]
//
// The DLL must be the NOHELLO_TESTHOST build (reads config + password from the ini named by
// %NOHELLO_TEST_CONFIG%, which this program sets). The ini's EnginePath should point at
// fake_engine.py; behaviour is steered through env vars the engine inherits:
//   NOHELLO_FAKE_EXIT, NOHELLO_FAKE_DELAY, NOHELLO_FAKE_ARGS_OUT, NOHELLO_FAKE_MARKER
#include "../common.h"
#include <stdio.h>

const CLSID CLSID_NoHelloProvider = { 0x6b1e4d8a, 0x3c2f, 0x4e7b, { 0x9a, 0x51, 0x0d, 0x2c, 0x8f, 0x1e, 0x7a, 0x43 } };
// common.h declares these for the DLL; the testhost does not link Dll.cpp.
HINSTANCE g_hinst = nullptr;
void DllAddRef() {}
void DllRelease() {}

typedef HRESULT(STDAPICALLTYPE* PFN_DllGetClassObject)(REFCLSID, REFIID, void**);
typedef HRESULT(STDAPICALLTYPE* PFN_DllCanUnloadNow)();

static int  g_failures = 0;
static int  g_passes = 0;
static bool g_verbose = true;

#define CHECK(cond, ...)                                                   \
    do                                                                     \
    {                                                                      \
        if (cond)                                                          \
        {                                                                  \
            ++g_passes;                                                    \
            if (g_verbose) { wprintf(L"  [PASS] "); wprintf(__VA_ARGS__); wprintf(L"\n"); } \
        }                                                                  \
        else                                                               \
        {                                                                  \
            ++g_failures;                                                  \
            wprintf(L"  [FAIL] "); wprintf(__VA_ARGS__); wprintf(L"\n");   \
        }                                                                  \
    } while (0)

// ---- expected values --------------------------------------------------------------------------
struct Expected
{
    WCHAR user[257];
    WCHAR domain[256];
    WCHAR password[257];
    WCHAR sid[192];
    ULONG authPackage;
};
static Expected g_exp;

// ---- fakes ------------------------------------------------------------------------------------
class FakeProviderEvents final : public ICredentialProviderEvents
{
public:
    FakeProviderEvents() : m_cRef(1), m_count(0), m_ctx(0) { m_h = CreateEventW(nullptr, FALSE, FALSE, nullptr); }
    IFACEMETHODIMP QueryInterface(REFIID riid, void** ppv) override
    {
        *ppv = nullptr;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_ICredentialProviderEvents))
        {
            *ppv = static_cast<ICredentialProviderEvents*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    IFACEMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&m_cRef); }
    IFACEMETHODIMP_(ULONG) Release() override
    {
        LONG c = InterlockedDecrement(&m_cRef);
        if (c == 0) { delete this; }
        return c;
    }
    IFACEMETHODIMP CredentialsChanged(UINT_PTR upAdviseContext) override
    {
        m_ctx = upAdviseContext;
        InterlockedIncrement(&m_count);
        if (g_verbose) { wprintf(L"    <- CredentialsChanged(ctx=0x%llx) on thread %lu\n", (unsigned long long)upAdviseContext, GetCurrentThreadId()); }
        SetEvent(m_h);
        return S_OK;
    }
    HANDLE   m_h;
    LONG     m_count;
    UINT_PTR m_ctx;
private:
    ~FakeProviderEvents() { CloseHandle(m_h); }
    LONG m_cRef;
};

class FakeCredEvents final : public ICredentialProviderCredentialEvents
{
public:
    FakeCredEvents() : m_cRef(1), m_count(0) {}
    IFACEMETHODIMP QueryInterface(REFIID riid, void** ppv) override
    {
        *ppv = nullptr;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_ICredentialProviderCredentialEvents))
        {
            *ppv = static_cast<ICredentialProviderCredentialEvents*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    IFACEMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&m_cRef); }
    IFACEMETHODIMP_(ULONG) Release() override
    {
        LONG c = InterlockedDecrement(&m_cRef);
        if (c == 0) { delete this; }
        return c;
    }
    IFACEMETHODIMP SetFieldString(ICredentialProviderCredential*, DWORD dwFieldID, LPCWSTR psz) override
    {
        InterlockedIncrement(&m_count);
        if (g_verbose) { wprintf(L"    <- SetFieldString(field %lu, \"%ls\")\n", dwFieldID, psz ? psz : L"(null)"); }
        return S_OK;
    }
    IFACEMETHODIMP SetFieldState(ICredentialProviderCredential*, DWORD, CREDENTIAL_PROVIDER_FIELD_STATE) override { return S_OK; }
    IFACEMETHODIMP SetFieldInteractiveState(ICredentialProviderCredential*, DWORD, CREDENTIAL_PROVIDER_FIELD_INTERACTIVE_STATE) override { return S_OK; }
    IFACEMETHODIMP SetFieldCheckbox(ICredentialProviderCredential*, DWORD, BOOL, LPCWSTR) override { return S_OK; }
    IFACEMETHODIMP SetFieldBitmap(ICredentialProviderCredential*, DWORD, HBITMAP) override { return S_OK; }
    IFACEMETHODIMP SetFieldComboBoxSelectedItem(ICredentialProviderCredential*, DWORD, DWORD) override { return S_OK; }
    IFACEMETHODIMP DeleteFieldComboBoxItem(ICredentialProviderCredential*, DWORD, DWORD) override { return S_OK; }
    IFACEMETHODIMP AppendFieldComboBoxItem(ICredentialProviderCredential*, DWORD, LPCWSTR) override { return S_OK; }
    IFACEMETHODIMP SetFieldSubmitButton(ICredentialProviderCredential*, DWORD, DWORD) override { return S_OK; }
    IFACEMETHODIMP OnCreatingWindow(HWND* phwnd) override
    {
        *phwnd = GetConsoleWindow();
        return S_OK;
    }
    LONG m_count;
private:
    ~FakeCredEvents() {}
    LONG m_cRef;
};

// ---- helpers ----------------------------------------------------------------------------------
static bool WaitPumping(HANDLE h, DWORD ms)
{
    ULONGLONG end = GetTickCount64() + ms;
    for (;;)
    {
        ULONGLONG now = GetTickCount64();
        if (now >= end)
        {
            return false;
        }
        DWORD w = MsgWaitForMultipleObjects(1, &h, FALSE, static_cast<DWORD>(end - now), QS_ALLINPUT);
        if (w == WAIT_OBJECT_0)
        {
            return true;
        }
        if (w == WAIT_OBJECT_0 + 1)
        {
            MSG msg;
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
            {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            continue;
        }
        return false;
    }
}

static bool GetStatus(ICredentialProviderCredential* pcred, PWSTR psz, size_t cch)
{
    PWSTR p = nullptr;
    psz[0] = L'\0';
    if (FAILED(pcred->GetStringValue(NHFI_STATUS, &p)) || p == nullptr)
    {
        return false;
    }
    (void)StringCchCopyW(psz, cch, p);
    CoTaskMemFree(p);
    return true;
}

static bool WaitForStatus(ICredentialProviderCredential* pcred, PCWSTR pszExpected, DWORD ms)
{
    ULONGLONG end = GetTickCount64() + ms;
    WCHAR sz[256];
    while (GetTickCount64() < end)
    {
        if (GetStatus(pcred, sz, ARRAYSIZE(sz)) && wcscmp(sz, pszExpected) == 0)
        {
            return true;
        }
        Sleep(50);
    }
    return false;
}

static bool CheckPackedString(const BYTE* pb, DWORD cb, const UNICODE_STRING& us, PCWSTR pszExpected, PCWSTR pszName)
{
    ULONG_PTR off = reinterpret_cast<ULONG_PTR>(us.Buffer);
    size_t cbExpected = wcslen(pszExpected) * sizeof(WCHAR);
    bool fInBounds = off >= sizeof(KERB_INTERACTIVE_UNLOCK_LOGON) && off + us.Length <= cb && (us.Length % 2) == 0 &&
                     us.MaximumLength >= us.Length;
    CHECK(fInBounds, L"%ls: offset %llu len %u max %u within %lu-byte buffer", pszName, (unsigned long long)off, us.Length, us.MaximumLength, cb);
    if (!fInBounds)
    {
        return false;
    }
    bool fMatch = us.Length == cbExpected && memcmp(pb + off, pszExpected, cbExpected) == 0;
    CHECK(fMatch, L"%ls content matches expected", pszName);
    return fMatch;
}

static void ValidateSerialization(const CREDENTIAL_PROVIDER_CREDENTIAL_SERIALIZATION& cs, KERB_LOGON_SUBMIT_TYPE expectedType)
{
    CHECK(IsEqualCLSID(cs.clsidCredentialProvider, CLSID_NoHelloProvider), L"serialization clsid is NoHello");
    CHECK(cs.ulAuthenticationPackage == g_exp.authPackage, L"auth package = Negotiate (%lu, expected %lu)", cs.ulAuthenticationPackage, g_exp.authPackage);
    bool fSize = cs.rgbSerialization != nullptr && cs.cbSerialization >= sizeof(KERB_INTERACTIVE_UNLOCK_LOGON);
    CHECK(fSize, L"serialization buffer present (%lu bytes)", cs.cbSerialization);
    if (!fSize)
    {
        return;
    }
    const KERB_INTERACTIVE_UNLOCK_LOGON* pk = reinterpret_cast<const KERB_INTERACTIVE_UNLOCK_LOGON*>(cs.rgbSerialization);
    CHECK(pk->Logon.MessageType == expectedType, L"MessageType = %d (expected %d)", (int)pk->Logon.MessageType, (int)expectedType);
    CHECK(pk->LogonId.LowPart == 0 && pk->LogonId.HighPart == 0, L"LogonId zero");
    size_t cbExpectedTotal = sizeof(KERB_INTERACTIVE_UNLOCK_LOGON) +
                             (wcslen(g_exp.domain) + wcslen(g_exp.user) + wcslen(g_exp.password)) * sizeof(WCHAR);
    CHECK(cs.cbSerialization == cbExpectedTotal, L"cbSerialization exact (%lu == %zu)", cs.cbSerialization, cbExpectedTotal);
    CheckPackedString(cs.rgbSerialization, cs.cbSerialization, pk->Logon.LogonDomainName, g_exp.domain, L"LogonDomainName");
    CheckPackedString(cs.rgbSerialization, cs.cbSerialization, pk->Logon.UserName, g_exp.user, L"UserName");
    CheckPackedString(cs.rgbSerialization, cs.cbSerialization, pk->Logon.Password, g_exp.password, L"Password");
}

static void FreeSerialization(CREDENTIAL_PROVIDER_CREDENTIAL_SERIALIZATION* pcs)
{
    if (pcs->rgbSerialization)
    {
        SecureZeroMemory(pcs->rgbSerialization, pcs->cbSerialization);
        CoTaskMemFree(pcs->rgbSerialization);
    }
    ZeroMemory(pcs, sizeof(*pcs));
}

static bool ReadFileUtf8(PCWSTR pszPath, PWSTR psz, int cch)
{
    psz[0] = L'\0';
    HANDLE h = CreateFileW(pszPath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE)
    {
        return false;
    }
    char buf[4096];
    DWORD cb = 0;
    BOOL ok = ReadFile(h, buf, sizeof(buf) - 1, &cb, nullptr);
    CloseHandle(h);
    if (!ok)
    {
        return false;
    }
    int n = MultiByteToWideChar(CP_UTF8, 0, buf, static_cast<int>(cb), psz, cch - 1);
    psz[n > 0 ? n : 0] = L'\0';
    return true;
}

// ---- test phases ------------------------------------------------------------------------------
// Full happy path, as LogonUI would drive it on the lock screen.
static void RunUnlockCycle(IClassFactory* pcf, PCWSTR pszArgsOut)
{
    SetEnvironmentVariableW(L"NOHELLO_FAKE_EXIT", L"0");
    SetEnvironmentVariableW(L"NOHELLO_FAKE_DELAY", L"1");
    if (pszArgsOut)
    {
        DeleteFileW(pszArgsOut);
    }

    ICredentialProvider* pcp = nullptr;
    HRESULT hr = pcf->CreateInstance(nullptr, IID_PPV_ARGS(&pcp));
    CHECK(SUCCEEDED(hr) && pcp, L"CreateInstance(ICredentialProvider) hr=0x%08lx", hr);
    if (!pcp)
    {
        return;
    }

    ICredentialProviderSetUserArray* psua = nullptr;
    hr = pcp->QueryInterface(IID_PPV_ARGS(&psua));
    CHECK(SUCCEEDED(hr), L"QI ICredentialProviderSetUserArray hr=0x%08lx", hr);
    if (psua)
    {
        psua->Release();
    }

    hr = pcp->SetUsageScenario(CPUS_UNLOCK_WORKSTATION, 0);
    CHECK(hr == S_OK, L"SetUsageScenario(CPUS_UNLOCK_WORKSTATION) hr=0x%08lx", hr);

    DWORD cFields = 0;
    hr = pcp->GetFieldDescriptorCount(&cFields);
    CHECK(SUCCEEDED(hr) && cFields == NHFI_NUM_FIELDS, L"GetFieldDescriptorCount = %lu", cFields);
    for (DWORD i = 0; i < cFields; ++i)
    {
        CREDENTIAL_PROVIDER_FIELD_DESCRIPTOR* pfd = nullptr;
        hr = pcp->GetFieldDescriptorAt(i, &pfd);
        CHECK(SUCCEEDED(hr) && pfd && pfd->dwFieldID == i, L"field %lu: type %d label \"%ls\"", i,
              pfd ? (int)pfd->cpft : -1, (pfd && pfd->pszLabel) ? pfd->pszLabel : L"");
        if (pfd)
        {
            CoTaskMemFree(pfd->pszLabel);
            CoTaskMemFree(pfd);
        }
    }
    CREDENTIAL_PROVIDER_FIELD_DESCRIPTOR* pfdBad = reinterpret_cast<CREDENTIAL_PROVIDER_FIELD_DESCRIPTOR*>(1);
    hr = pcp->GetFieldDescriptorAt(cFields, &pfdBad);
    CHECK(hr == E_INVALIDARG && pfdBad == nullptr, L"GetFieldDescriptorAt(out of range) -> E_INVALIDARG, null out");

    FakeProviderEvents* pev = new FakeProviderEvents();
    const UINT_PTR ctx = 0xC0FFEE;
    ULONGLONG tAdvise = GetTickCount64();
    hr = pcp->Advise(pev, ctx);
    CHECK(SUCCEEDED(hr), L"Advise hr=0x%08lx", hr);

    DWORD count = 0, def = 0;
    BOOL fAuto = TRUE;
    hr = pcp->GetCredentialCount(&count, &def, &fAuto);
    CHECK(SUCCEEDED(hr) && count == 1 && def == CREDENTIAL_PROVIDER_NO_DEFAULT && !fAuto,
          L"GetCredentialCount before match: count=%lu default=0x%lx auto=%d", count, def, fAuto);

    ICredentialProviderCredential* pcred = nullptr;
    hr = pcp->GetCredentialAt(0, &pcred);
    CHECK(SUCCEEDED(hr) && pcred, L"GetCredentialAt(0) hr=0x%08lx", hr);
    ICredentialProviderCredential* pcredBad = nullptr;
    CHECK(pcp->GetCredentialAt(1, &pcredBad) == E_INVALIDARG && !pcredBad, L"GetCredentialAt(1) -> E_INVALIDARG");
    if (!pcred)
    {
        pcp->UnAdvise();
        pcp->Release();
        pev->Release();
        return;
    }

    FakeCredEvents* pce = new FakeCredEvents();
    hr = pcred->Advise(pce);
    CHECK(SUCCEEDED(hr), L"credential Advise hr=0x%08lx", hr);

    for (DWORD i = 0; i < NHFI_NUM_FIELDS; ++i)
    {
        CREDENTIAL_PROVIDER_FIELD_STATE fs;
        CREDENTIAL_PROVIDER_FIELD_INTERACTIVE_STATE fis;
        hr = pcred->GetFieldState(i, &fs, &fis);
        CHECK(SUCCEEDED(hr), L"GetFieldState(%lu) = %d/%d", i, (int)fs, (int)fis);
    }
    PWSTR psz = nullptr;
    hr = pcred->GetStringValue(NHFI_LARGE_TEXT, &psz);
    CHECK(SUCCEEDED(hr) && psz && wcscmp(psz, L"NoHello") == 0, L"large text = \"%ls\"", psz ? psz : L"");
    CoTaskMemFree(psz);
    psz = nullptr;
    hr = pcred->GetStringValue(NHFI_RETRY, &psz);
    CHECK(SUCCEEDED(hr) && psz, L"command link = \"%ls\"", psz ? psz : L"");
    CoTaskMemFree(psz);

    HBITMAP hbmp = nullptr;
    hr = pcred->GetBitmapValue(NHFI_TILEIMAGE, &hbmp);
    BITMAP bm = {};
    bool fBmp = SUCCEEDED(hr) && hbmp && GetObjectW(hbmp, sizeof(bm), &bm) == sizeof(bm) && bm.bmWidth == 128 && bm.bmHeight == 128;
    CHECK(fBmp, L"tile bitmap 128x128 (hr=0x%08lx, %ldx%ld, %u bpp)", hr, bm.bmWidth, bm.bmHeight, bm.bmBitsPixel);
    if (hbmp)
    {
        DeleteObject(hbmp);
    }

    ICredentialProviderCredential2* pcred2 = nullptr;
    hr = pcred->QueryInterface(IID_PPV_ARGS(&pcred2));
    CHECK(SUCCEEDED(hr) && pcred2, L"QI ICredentialProviderCredential2");
    if (pcred2)
    {
        PWSTR pszSid = nullptr;
        hr = pcred2->GetUserSid(&pszSid);
        CHECK(SUCCEEDED(hr) && pszSid && _wcsicmp(pszSid, g_exp.sid) == 0, L"GetUserSid = %ls (expected %ls)", pszSid ? pszSid : L"(null)", g_exp.sid);
        CoTaskMemFree(pszSid);
        pcred2->Release();
    }

    // ---- wait for the fake engine's match ----
    bool fChanged = WaitPumping(pev->m_h, 20000);
    CHECK(fChanged, L"CredentialsChanged received after %llu ms", GetTickCount64() - tAdvise);
    CHECK(pev->m_ctx == ctx, L"advise context round-tripped (0x%llx)", (unsigned long long)pev->m_ctx);

    if (pszArgsOut)
    {
        WCHAR szArgs[2048];
        bool fArgs = ReadFileUtf8(pszArgsOut, szArgs, ARRAYSIZE(szArgs));
        WCHAR szUserArg[300];
        (void)StringCchPrintfW(szUserArg, ARRAYSIZE(szUserArg), L"\"--user\", \"%ls\"", g_exp.user);
        CHECK(fArgs && wcsstr(szArgs, L"\"verify\"") && wcsstr(szArgs, szUserArg) && wcsstr(szArgs, L"\"--timeout\""),
              L"engine argv: %ls", szArgs);
    }

    hr = pcp->GetCredentialCount(&count, &def, &fAuto);
    CHECK(SUCCEEDED(hr) && count == 1 && def == 0 && fAuto, L"GetCredentialCount after match: count=%lu default=%lu auto=%d", count, def, fAuto);

    BOOL fSelAuto = FALSE;
    hr = pcred->SetSelected(&fSelAuto);
    CHECK(SUCCEEDED(hr) && fSelAuto, L"SetSelected -> autoLogon=%d", fSelAuto);

    CREDENTIAL_PROVIDER_GET_SERIALIZATION_RESPONSE gsr;
    CREDENTIAL_PROVIDER_CREDENTIAL_SERIALIZATION cs;
    PWSTR pszStatus = nullptr;
    CREDENTIAL_PROVIDER_STATUS_ICON icon;
    hr = pcred->GetSerialization(&gsr, &cs, &pszStatus, &icon);
    CHECK(SUCCEEDED(hr) && gsr == CPGSR_RETURN_CREDENTIAL_FINISHED, L"GetSerialization -> hr=0x%08lx gsr=%d", hr, (int)gsr);
    if (SUCCEEDED(hr) && gsr == CPGSR_RETURN_CREDENTIAL_FINISHED)
    {
        ValidateSerialization(cs, KerbWorkstationUnlockLogon);
    }
    FreeSerialization(&cs);
    CoTaskMemFree(pszStatus);
    pszStatus = nullptr;

    // ---- one attempt only ----
    hr = pcred->GetSerialization(&gsr, &cs, &pszStatus, &icon);
    CHECK(SUCCEEDED(hr) && gsr == CPGSR_NO_CREDENTIAL_NOT_FINISHED && cs.rgbSerialization == nullptr,
          L"second GetSerialization -> not finished (gsr=%d)", (int)gsr);
    FreeSerialization(&cs);
    CoTaskMemFree(pszStatus);
    pszStatus = nullptr;
    hr = pcp->GetCredentialCount(&count, &def, &fAuto);
    CHECK(SUCCEEDED(hr) && !fAuto && def == CREDENTIAL_PROVIDER_NO_DEFAULT, L"ready flag reset after attempt (auto=%d)", fAuto);

    // ---- logon failure is shown, no auto retry ----
    LONG changesBefore = pev->m_count;
    hr = pcred->ReportResult(STATUS_LOGON_FAILURE, 0, &pszStatus, &icon);
    CHECK(SUCCEEDED(hr), L"ReportResult(STATUS_LOGON_FAILURE) hr=0x%08lx", hr);
    CoTaskMemFree(pszStatus);
    pszStatus = nullptr;
    WCHAR szStatus[256];
    GetStatus(pcred, szStatus, ARRAYSIZE(szStatus));
    CHECK(wcscmp(szStatus, NH_TEXT_LOGONFAILED) == 0, L"status after failure: \"%ls\"", szStatus);
    Sleep(1500);
    CHECK(pev->m_count == changesBefore, L"no auto-retry after failed logon");

    // ---- Retry link re-runs the scan ----
    hr = pcred->CommandLinkClicked(NHFI_RETRY);
    CHECK(SUCCEEDED(hr), L"CommandLinkClicked(Retry) hr=0x%08lx", hr);
    hr = pcred->CommandLinkClicked(NHFI_RETRY);
    CHECK(SUCCEEDED(hr), L"second Retry while scanning is harmless hr=0x%08lx", hr);
    fChanged = WaitPumping(pev->m_h, 20000);
    CHECK(fChanged, L"CredentialsChanged after Retry");
    hr = pcred->GetSerialization(&gsr, &cs, &pszStatus, &icon);
    CHECK(SUCCEEDED(hr) && gsr == CPGSR_RETURN_CREDENTIAL_FINISHED, L"GetSerialization after Retry gsr=%d", (int)gsr);
    if (SUCCEEDED(hr) && gsr == CPGSR_RETURN_CREDENTIAL_FINISHED)
    {
        ValidateSerialization(cs, KerbWorkstationUnlockLogon);
    }
    FreeSerialization(&cs);
    CoTaskMemFree(pszStatus);
    pszStatus = nullptr;
    hr = pcred->ReportResult(STATUS_SUCCESS, 0, &pszStatus, &icon);
    CHECK(SUCCEEDED(hr), L"ReportResult(STATUS_SUCCESS)");
    CoTaskMemFree(pszStatus);

    // ---- immediate Retry right after a finished scan must not be swallowed ----
    hr = pcred->CommandLinkClicked(NHFI_RETRY);
    CHECK(SUCCEEDED(hr), L"Retry immediately after previous scan hr=0x%08lx", hr);
    fChanged = WaitPumping(pev->m_h, 20000);
    CHECK(fChanged, L"CredentialsChanged after immediate Retry");

    pcred->UnAdvise();
    pcred->Release();
    pce->Release();
    hr = pcp->UnAdvise();
    CHECK(SUCCEEDED(hr), L"UnAdvise hr=0x%08lx", hr);
    pcp->Release();
    pev->Release();
}

// CPUS_LOGON produces a KerbInteractiveLogon serialization.
static void RunLogonScenario(IClassFactory* pcf)
{
    SetEnvironmentVariableW(L"NOHELLO_FAKE_EXIT", L"0");
    SetEnvironmentVariableW(L"NOHELLO_FAKE_DELAY", L"0.5");
    ICredentialProvider* pcp = nullptr;
    if (FAILED(pcf->CreateInstance(nullptr, IID_PPV_ARGS(&pcp))))
    {
        CHECK(false, L"CreateInstance");
        return;
    }
    HRESULT hr = pcp->SetUsageScenario(CPUS_LOGON, 0);
    CHECK(hr == S_OK, L"SetUsageScenario(CPUS_LOGON)");
    FakeProviderEvents* pev = new FakeProviderEvents();
    pcp->Advise(pev, 5);
    CHECK(WaitPumping(pev->m_h, 15000), L"[logon] CredentialsChanged");
    ICredentialProviderCredential* pcred = nullptr;
    if (SUCCEEDED(pcp->GetCredentialAt(0, &pcred)) && pcred)
    {
        CREDENTIAL_PROVIDER_GET_SERIALIZATION_RESPONSE gsr;
        CREDENTIAL_PROVIDER_CREDENTIAL_SERIALIZATION cs;
        PWSTR pszStatus = nullptr;
        CREDENTIAL_PROVIDER_STATUS_ICON icon;
        hr = pcred->GetSerialization(&gsr, &cs, &pszStatus, &icon);
        CHECK(SUCCEEDED(hr) && gsr == CPGSR_RETURN_CREDENTIAL_FINISHED, L"[logon] GetSerialization gsr=%d", (int)gsr);
        if (SUCCEEDED(hr) && gsr == CPGSR_RETURN_CREDENTIAL_FINISHED)
        {
            ValidateSerialization(cs, KerbInteractiveLogon);
        }
        FreeSerialization(&cs);
        CoTaskMemFree(pszStatus);
        pcred->Release();
    }
    pcp->UnAdvise();
    pcp->Release();
    pev->Release();
}

// After a rejected sign-in, credentials created later in the same process must not auto-scan
// (stale stored password must not loop into an account lockout); Retry still works; success clears it.
static bool LogonFailedStep(IClassFactory* pcf, bool fExpectAuto, NTSTATUS ntsReport, PCWSTR pszTag)
{
    ICredentialProvider* pcp = nullptr;
    if (FAILED(pcf->CreateInstance(nullptr, IID_PPV_ARGS(&pcp))) || !pcp)
    {
        CHECK(false, L"[%ls] CreateInstance", pszTag);
        return false;
    }
    pcp->SetUsageScenario(CPUS_UNLOCK_WORKSTATION, 0);
    FakeProviderEvents* pev = new FakeProviderEvents();
    pcp->Advise(pev, 7);
    ICredentialProviderCredential* pcred = nullptr;
    pcp->GetCredentialAt(0, &pcred);
    bool fChanged = WaitPumping(pev->m_h, fExpectAuto ? 15000 : 3000);
    CHECK(fChanged == fExpectAuto, L"[%ls] auto scan %ls", pszTag, fExpectAuto ? L"ran and matched" : L"suppressed");
    if (pcred && !fExpectAuto)
    {
        WCHAR szStatus[256];
        GetStatus(pcred, szStatus, ARRAYSIZE(szStatus));
        CHECK(wcscmp(szStatus, NH_TEXT_LOGONFAILED) == 0, L"[%ls] status: \"%ls\"", pszTag, szStatus);
        CHECK(SUCCEEDED(pcred->CommandLinkClicked(NHFI_RETRY)), L"[%ls] Retry", pszTag);
        fChanged = WaitPumping(pev->m_h, 15000);
        CHECK(fChanged, L"[%ls] manual Retry still matches", pszTag);
    }
    if (pcred && fChanged)
    {
        CREDENTIAL_PROVIDER_GET_SERIALIZATION_RESPONSE gsr;
        CREDENTIAL_PROVIDER_CREDENTIAL_SERIALIZATION cs;
        PWSTR pszStatus = nullptr;
        CREDENTIAL_PROVIDER_STATUS_ICON icon;
        HRESULT hr = pcred->GetSerialization(&gsr, &cs, &pszStatus, &icon);
        CHECK(SUCCEEDED(hr) && gsr == CPGSR_RETURN_CREDENTIAL_FINISHED, L"[%ls] GetSerialization gsr=%d", pszTag, (int)gsr);
        FreeSerialization(&cs);
        CoTaskMemFree(pszStatus);
        pszStatus = nullptr;
        pcred->ReportResult(ntsReport, 0, &pszStatus, &icon);
        CoTaskMemFree(pszStatus);
    }
    if (pcred)
    {
        pcred->Release();
    }
    pcp->UnAdvise();
    pcp->Release();
    pev->Release();
    return fChanged;
}

static void RunLogonFailedNoLoop(IClassFactory* pcf)
{
    SetEnvironmentVariableW(L"NOHELLO_FAKE_EXIT", L"0");
    SetEnvironmentVariableW(L"NOHELLO_FAKE_DELAY", L"0.5");
    LogonFailedStep(pcf, true, STATUS_LOGON_FAILURE, L"fail-1");     // match, logon rejected
    LogonFailedStep(pcf, false, STATUS_LOGON_FAILURE, L"fail-2");    // no auto scan; Retry; rejected again
    LogonFailedStep(pcf, false, STATUS_SUCCESS, L"recover");         // still no auto scan; Retry; success
    LogonFailedStep(pcf, true, STATUS_SUCCESS, L"cleared");          // auto scan is back
}

// Engine reports "no match" etc: status updates, no CredentialsChanged, no auto-logon.
static void RunNoMatch(IClassFactory* pcf, PCWSTR pszExitCode, PCWSTR pszExpectedStatus)
{
    SetEnvironmentVariableW(L"NOHELLO_FAKE_EXIT", pszExitCode);
    SetEnvironmentVariableW(L"NOHELLO_FAKE_DELAY", L"0.5");
    ICredentialProvider* pcp = nullptr;
    if (FAILED(pcf->CreateInstance(nullptr, IID_PPV_ARGS(&pcp))))
    {
        CHECK(false, L"CreateInstance");
        return;
    }
    pcp->SetUsageScenario(CPUS_LOGON, 0);
    FakeProviderEvents* pev = new FakeProviderEvents();
    pcp->Advise(pev, 1);
    ICredentialProviderCredential* pcred = nullptr;
    HRESULT hr = pcp->GetCredentialAt(0, &pcred);
    CHECK(SUCCEEDED(hr) && pcred, L"[exit %ls] GetCredentialAt", pszExitCode);
    if (pcred)
    {
        bool fStatus = WaitForStatus(pcred, pszExpectedStatus, 15000);
        WCHAR sz[256];
        GetStatus(pcred, sz, ARRAYSIZE(sz));
        CHECK(fStatus, L"[exit %ls] status = \"%ls\"", pszExitCode, sz);
        CHECK(pev->m_count == 0, L"[exit %ls] no CredentialsChanged", pszExitCode);
        DWORD count = 0, def = 0;
        BOOL fAuto = TRUE;
        pcp->GetCredentialCount(&count, &def, &fAuto);
        CHECK(!fAuto, L"[exit %ls] no auto-logon", pszExitCode);
        CREDENTIAL_PROVIDER_GET_SERIALIZATION_RESPONSE gsr;
        CREDENTIAL_PROVIDER_CREDENTIAL_SERIALIZATION cs;
        PWSTR pszStatus = nullptr;
        CREDENTIAL_PROVIDER_STATUS_ICON icon;
        hr = pcred->GetSerialization(&gsr, &cs, &pszStatus, &icon);
        CHECK(SUCCEEDED(hr) && gsr == CPGSR_NO_CREDENTIAL_NOT_FINISHED, L"[exit %ls] GetSerialization refuses without match", pszExitCode);
        FreeSerialization(&cs);
        CoTaskMemFree(pszStatus);
        pcred->Release();
    }
    pcp->UnAdvise();
    pcp->Release();
    pev->Release();
}

// Engine hangs past timeout+5 s: CP must kill it and report "not recognised".
static void RunHardCeiling(IClassFactory* pcf, PCWSTR pszMarker)
{
    SetEnvironmentVariableW(L"NOHELLO_FAKE_EXIT", L"0");
    SetEnvironmentVariableW(L"NOHELLO_FAKE_DELAY", L"30");
    SetEnvironmentVariableW(L"NOHELLO_FAKE_MARKER", pszMarker);
    DeleteFileW(pszMarker);
    ICredentialProvider* pcp = nullptr;
    if (FAILED(pcf->CreateInstance(nullptr, IID_PPV_ARGS(&pcp))))
    {
        CHECK(false, L"CreateInstance");
        return;
    }
    pcp->SetUsageScenario(CPUS_UNLOCK_WORKSTATION, 0);
    FakeProviderEvents* pev = new FakeProviderEvents();
    ULONGLONG t0 = GetTickCount64();
    pcp->Advise(pev, 4);
    ICredentialProviderCredential* pcred = nullptr;
    if (SUCCEEDED(pcp->GetCredentialAt(0, &pcred)) && pcred)
    {
        bool f = WaitForStatus(pcred, NH_TEXT_NOMATCH, 20000);
        ULONGLONG dt = GetTickCount64() - t0;
        CHECK(f && dt >= 9000 && dt < 13000, L"hung engine killed at ceiling after %llu ms (TimeoutSec 5 + 5)", dt);
        CHECK(pev->m_count == 0, L"no CredentialsChanged for hung engine");
        pcred->Release();
    }
    pcp->UnAdvise();
    pcp->Release();
    pev->Release();
    CHECK(GetFileAttributesW(pszMarker) == INVALID_FILE_ATTRIBUTES, L"hung engine did not complete");
    SetEnvironmentVariableW(L"NOHELLO_FAKE_MARKER", nullptr);
}

// UnAdvise / Release while the engine is still running: must return fast and kill the engine.
static void RunCancel(IClassFactory* pcf, PCWSTR pszMarker)
{
    SetEnvironmentVariableW(L"NOHELLO_FAKE_EXIT", L"0");
    SetEnvironmentVariableW(L"NOHELLO_FAKE_DELAY", L"8");
    SetEnvironmentVariableW(L"NOHELLO_FAKE_MARKER", pszMarker);
    DeleteFileW(pszMarker);

    ICredentialProvider* pcp = nullptr;
    if (FAILED(pcf->CreateInstance(nullptr, IID_PPV_ARGS(&pcp))))
    {
        CHECK(false, L"CreateInstance");
        return;
    }
    pcp->SetUsageScenario(CPUS_UNLOCK_WORKSTATION, 0);
    FakeProviderEvents* pev = new FakeProviderEvents();
    pcp->Advise(pev, 2);
    Sleep(1500);  // engine is now running
    ULONGLONG t0 = GetTickCount64();
    pcp->UnAdvise();
    pcp->Release();
    ULONGLONG dt = GetTickCount64() - t0;
    CHECK(dt < 3000, L"UnAdvise+Release during scan returned in %llu ms", dt);
    Sleep(8000);  // past the point where the fake engine would have finished
    CHECK(GetFileAttributesW(pszMarker) == INVALID_FILE_ATTRIBUTES, L"engine was killed (no completion marker)");
    CHECK(pev->m_count == 0, L"no CredentialsChanged after UnAdvise");
    pev->Release();
    SetEnvironmentVariableW(L"NOHELLO_FAKE_MARKER", nullptr);
}

// Release without UnAdvise during a scan (LogonUI should not do this, but it must not hang/crash).
static void RunReleaseWithoutUnadvise(IClassFactory* pcf)
{
    SetEnvironmentVariableW(L"NOHELLO_FAKE_DELAY", L"5");
    ICredentialProvider* pcp = nullptr;
    if (FAILED(pcf->CreateInstance(nullptr, IID_PPV_ARGS(&pcp))))
    {
        CHECK(false, L"CreateInstance");
        return;
    }
    pcp->SetUsageScenario(CPUS_UNLOCK_WORKSTATION, 0);
    FakeProviderEvents* pev = new FakeProviderEvents();
    pcp->Advise(pev, 3);
    Sleep(500);
    ULONGLONG t0 = GetTickCount64();
    pcp->Release();
    ULONGLONG dt = GetTickCount64() - t0;
    CHECK(dt < 3000, L"Release without UnAdvise during scan returned in %llu ms", dt);
    pev->Release();
}

static void RunScenarioChecks(IClassFactory* pcf)
{
    const CREDENTIAL_PROVIDER_USAGE_SCENARIO rg[] = { CPUS_CREDUI, CPUS_CHANGE_PASSWORD };
    for (CREDENTIAL_PROVIDER_USAGE_SCENARIO cpus : rg)
    {
        ICredentialProvider* pcp = nullptr;
        if (SUCCEEDED(pcf->CreateInstance(nullptr, IID_PPV_ARGS(&pcp))))
        {
            HRESULT hr = pcp->SetUsageScenario(cpus, 0);
            CHECK(hr == E_NOTIMPL, L"SetUsageScenario(%d) -> E_NOTIMPL (0x%08lx)", (int)cpus, hr);
            pcp->Release();
        }
    }
    IUnknown* punk = nullptr;
    HRESULT hr = pcf->CreateInstance(reinterpret_cast<IUnknown*>(pcf), IID_IUnknown, reinterpret_cast<void**>(&punk));
    CHECK(hr == CLASS_E_NOAGGREGATION && !punk, L"aggregation refused");
}

int wmain(int argc, wchar_t** argv)
{
    if (argc < 3)
    {
        fwprintf(stderr, L"usage: testhost.exe <NoHelloCP_test.dll> <test.ini> [cycles]\n");
        return 2;
    }
    PCWSTR pszDll = argv[1];
    WCHAR szIni[MAX_PATH];
    if (!GetFullPathNameW(argv[2], ARRAYSIZE(szIni), szIni, nullptr))
    {
        return 2;
    }
    int cCycles = argc > 3 ? _wtoi(argv[3]) : 5;
    if (cCycles < 2)
    {
        cCycles = 2;
    }
    SetEnvironmentVariableW(L"NOHELLO_TEST_CONFIG", szIni);

    // Expected values straight from the ini (resolved the same way the CP does).
    GetPrivateProfileStringW(L"NoHello", L"Username", L"", g_exp.user, ARRAYSIZE(g_exp.user), szIni);
    GetPrivateProfileStringW(L"NoHello", L"Domain", L"", g_exp.domain, ARRAYSIZE(g_exp.domain), szIni);
    GetPrivateProfileStringW(L"NoHello", L"Password", L"", g_exp.password, ARRAYSIZE(g_exp.password), szIni);
    if (g_exp.domain[0] == L'\0' || wcscmp(g_exp.domain, L".") == 0)
    {
        DWORD cch = ARRAYSIZE(g_exp.domain);
        GetComputerNameW(g_exp.domain, &cch);
    }
    {
        WCHAR szQ[520];
        StringCchPrintfW(szQ, ARRAYSIZE(szQ), L"%ls\\%ls", g_exp.domain, g_exp.user);
        BYTE sid[SECURITY_MAX_SID_SIZE];
        DWORD cbSid = sizeof(sid);
        WCHAR szRef[256];
        DWORD cchRef = ARRAYSIZE(szRef);
        SID_NAME_USE use;
        PWSTR pszSid = nullptr;
        if (LookupAccountNameW(nullptr, szQ, sid, &cbSid, szRef, &cchRef, &use) && ConvertSidToStringSidW(sid, &pszSid))
        {
            StringCchCopyW(g_exp.sid, ARRAYSIZE(g_exp.sid), pszSid);
            LocalFree(pszSid);
        }
        HANDLE hLsa = nullptr;
        NTSTATUS st = LsaConnectUntrusted(&hLsa);
        if (NT_SUCCESS(st))
        {
            LSA_STRING name;
            name.Buffer = const_cast<PCHAR>(NEGOSSP_NAME_A);
            name.Length = static_cast<USHORT>(strlen(name.Buffer));
            name.MaximumLength = name.Length + 1;
            st = LsaLookupAuthenticationPackage(hLsa, &name, &g_exp.authPackage);
            LsaDeregisterLogonProcess(hLsa);
        }
        CHECK(NT_SUCCESS(st), L"testhost's own Negotiate lookup succeeded (id %lu)", g_exp.authPackage);
    }
    wprintf(L"expected: %ls\\%ls sid=%ls\n", g_exp.domain, g_exp.user, g_exp.sid);

    WCHAR szDataDir[MAX_PATH], szArgsOut[MAX_PATH], szMarker[MAX_PATH];
    GetPrivateProfileStringW(L"NoHello", L"DataDir", L"", szDataDir, ARRAYSIZE(szDataDir), szIni);
    StringCchPrintfW(szArgsOut, ARRAYSIZE(szArgsOut), L"%ls\\fake_args.json", szDataDir);
    StringCchPrintfW(szMarker, ARRAYSIZE(szMarker), L"%ls\\fake_marker.txt", szDataDir);
    SetEnvironmentVariableW(L"NOHELLO_FAKE_ARGS_OUT", szArgsOut);

    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(hr))
    {
        return 2;
    }

    HMODULE hmod = LoadLibraryExW(pszDll, nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!hmod)
    {
        fwprintf(stderr, L"LoadLibrary(%ls) failed: %lu\n", pszDll, GetLastError());
        return 2;
    }
    auto pfnGetClassObject = reinterpret_cast<PFN_DllGetClassObject>(GetProcAddress(hmod, "DllGetClassObject"));
    auto pfnCanUnload = reinterpret_cast<PFN_DllCanUnloadNow>(GetProcAddress(hmod, "DllCanUnloadNow"));
    CHECK(pfnGetClassObject && pfnCanUnload, L"exports present");
    if (!pfnGetClassObject || !pfnCanUnload)
    {
        return 1;
    }

    IClassFactory* pcf = nullptr;
    IUnknown* punkBad = nullptr;
    CHECK(pfnGetClassObject(IID_IUnknown, IID_IClassFactory, reinterpret_cast<void**>(&punkBad)) == CLASS_E_CLASSNOTAVAILABLE,
          L"wrong CLSID refused");
    hr = pfnGetClassObject(CLSID_NoHelloProvider, IID_IClassFactory, reinterpret_cast<void**>(&pcf));
    CHECK(SUCCEEDED(hr) && pcf, L"DllGetClassObject hr=0x%08lx", hr);
    if (!pcf)
    {
        return 1;
    }

    wprintf(L"\n== scenario checks ==\n");
    RunScenarioChecks(pcf);

    wprintf(L"\n== unlock cycle 1 (verbose) ==\n");
    RunUnlockCycle(pcf, szArgsOut);
    Sleep(300);
    DWORD dwHandlesAfter1 = 0;
    GetProcessHandleCount(GetCurrentProcess(), &dwHandlesAfter1);

    wprintf(L"\n== unlock cycles 2..%d (quiet, handle-leak check) ==\n", cCycles);
    g_verbose = false;
    for (int i = 2; i <= cCycles; ++i)
    {
        RunUnlockCycle(pcf, nullptr);
    }
    Sleep(300);
    DWORD dwHandlesAfterN = 0;
    GetProcessHandleCount(GetCurrentProcess(), &dwHandlesAfterN);
    g_verbose = true;
    CHECK(dwHandlesAfterN <= dwHandlesAfter1 + 4, L"handle count stable: after cycle 1 = %lu, after cycle %d = %lu",
          dwHandlesAfter1, cCycles, dwHandlesAfterN);

    wprintf(L"\n== CPUS_LOGON ==\n");
    RunLogonScenario(pcf);

    wprintf(L"\n== failed sign-in: no auto-scan loop across new credentials ==\n");
    RunLogonFailedNoLoop(pcf);

    wprintf(L"\n== engine result mapping ==\n");
    RunNoMatch(pcf, L"1", NH_TEXT_NOMATCH);
    RunNoMatch(pcf, L"2", NH_TEXT_NOCAMERA);
    RunNoMatch(pcf, L"3", NH_TEXT_NOTENROLLED);
    RunNoMatch(pcf, L"4", NH_TEXT_ERROR);

    wprintf(L"\n== cancellation / hard ceiling ==\n");
    RunCancel(pcf, szMarker);
    RunHardCeiling(pcf, szMarker);
    RunReleaseWithoutUnadvise(pcf);

    pcf->Release();

    // Worker threads drop their refs just before exiting; give them a moment.
    HRESULT hrUnload = S_FALSE;
    for (int i = 0; i < 60 && hrUnload != S_OK; ++i)
    {
        hrUnload = pfnCanUnload();
        if (hrUnload != S_OK)
        {
            Sleep(100);
        }
    }
    CHECK(hrUnload == S_OK, L"DllCanUnloadNow == S_OK after all objects released");
    FreeLibrary(hmod);
    CoUninitialize();
    SecureZeroMemory(g_exp.password, sizeof(g_exp.password));

    wprintf(L"\n== RESULT: %d passed, %d failed ==\n", g_passes, g_failures);
    return g_failures ? 1 : 0;
}
