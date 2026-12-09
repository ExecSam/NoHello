// NoHello credential provider - helpers.
// KERB packing follows the KerbInteractiveUnlockLogonInit/Pack pattern from Microsoft's
// SampleV2CredentialProvider helpers.cpp, condensed into a single pack step.
#include "helpers.h"

#include <stdarg.h>

namespace
{
const WCHAR c_szRegKey[]     = L"SOFTWARE\\NoHello";
const WCHAR c_szSecretName[] = L"L$NoHello_Password";
const DWORD c_cbMaxLog       = 1024 * 1024;

SRWLOCK g_logLock = SRWLOCK_INIT;
WCHAR   g_szLogDir[MAX_PATH] = L"";  // empty = default (%ProgramData%\NoHello\logs)

void GetDefaultLogDir(_Out_writes_(cch) PWSTR psz, DWORD cch)
{
    WCHAR szPd[MAX_PATH];
    DWORD n = ExpandEnvironmentStringsW(L"%ProgramData%", szPd, ARRAYSIZE(szPd));
    if (n == 0 || n > ARRAYSIZE(szPd) || szPd[0] == L'%')
    {
        (void)StringCchCopyW(szPd, ARRAYSIZE(szPd), L"C:\\ProgramData");
    }
    if (FAILED(StringCchPrintfW(psz, cch, L"%ls\\NoHello\\logs", szPd)))
    {
        psz[0] = L'\0';
    }
}

bool IsSafeArg(PCWSTR psz)
{
    if (psz == nullptr || psz[0] == L'\0')
    {
        return false;
    }
    for (PCWSTR p = psz; *p; ++p)
    {
        if (*p == L'"' || *p < 0x20)
        {
            return false;
        }
    }
    return true;
}

bool IsExistingFile(PCWSTR psz)
{
    DWORD a = GetFileAttributesW(psz);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

void StripTrailingBackslashes(PWSTR psz)
{
    size_t cch = wcslen(psz);
    while (cch > 3 && psz[cch - 1] == L'\\')
    {
        psz[--cch] = L'\0';
    }
}

void ResolveDomain(_Inout_updates_(cch) PWSTR pszDomain, DWORD cch)
{
    if (pszDomain[0] == L'\0' || (pszDomain[0] == L'.' && pszDomain[1] == L'\0'))
    {
        WCHAR szComputer[MAX_COMPUTERNAME_LENGTH + 1];
        DWORD cchComputer = ARRAYSIZE(szComputer);
        if (GetComputerNameW(szComputer, &cchComputer))
        {
            (void)StringCchCopyW(pszDomain, cch, szComputer);
        }
    }
}

#ifdef NOHELLO_TESTHOST
// Test-only: config from an ini file named by %NOHELLO_TEST_CONFIG%. Never compiled into the
// shipped DLL (build.cmd builds the shipped DLL without NOHELLO_TESTHOST).
bool GetTestIni(_Out_writes_(cch) PWSTR pszIni, DWORD cch)
{
    DWORD n = GetEnvironmentVariableW(L"NOHELLO_TEST_CONFIG", pszIni, cch);
    return n > 0 && n < cch;
}
#endif

bool ReadRegString(HKEY hk, PCWSTR pszName, _Out_writes_(cch) PWSTR psz, DWORD cch)
{
    psz[0] = L'\0';
    DWORD cb = cch * sizeof(WCHAR);
    LSTATUS ls = RegGetValueW(hk, nullptr, pszName, RRF_RT_REG_SZ, nullptr, psz, &cb);
    if (ls != ERROR_SUCCESS)
    {
        psz[0] = L'\0';
        return false;
    }
    psz[cch - 1] = L'\0';
    return true;
}

bool ReadRegDword(HKEY hk, PCWSTR pszName, DWORD* pdw)
{
    DWORD cb = sizeof(DWORD);
    return RegGetValueW(hk, nullptr, pszName, RRF_RT_REG_DWORD, nullptr, pdw, &cb) == ERROR_SUCCESS;
}

void PackString(PCWSTR pszSource, size_t cbSource, BYTE* pbBase, BYTE** ppbNext, UNICODE_STRING* pus)
{
    pus->Length = static_cast<USHORT>(cbSource);
    pus->MaximumLength = static_cast<USHORT>(cbSource);
    if (cbSource)
    {
        CopyMemory(*ppbNext, pszSource, cbSource);
    }
    // Packed form: Buffer holds the offset from the start of the serialization.
    pus->Buffer = reinterpret_cast<PWSTR>(static_cast<ULONG_PTR>(*ppbNext - pbBase));
    *ppbNext += cbSource;
}
}  // namespace

// ================================================================================================
// Logging
// ================================================================================================
void NhSetLogDirectory(PCWSTR pszDir)
{
    AcquireSRWLockExclusive(&g_logLock);
    if (FAILED(StringCchCopyW(g_szLogDir, ARRAYSIZE(g_szLogDir), pszDir ? pszDir : L"")))
    {
        g_szLogDir[0] = L'\0';
    }
    ReleaseSRWLockExclusive(&g_logLock);
}

void NhLog(_Printf_format_string_ PCWSTR pszFormat, ...)
{
    WCHAR szMsg[1024];
    va_list args;
    va_start(args, pszFormat);
    HRESULT hr = StringCchVPrintfW(szMsg, ARRAYSIZE(szMsg), pszFormat, args);
    va_end(args);
    if (FAILED(hr) && hr != STRSAFE_E_INSUFFICIENT_BUFFER)
    {
        return;
    }

    SYSTEMTIME st;
    GetLocalTime(&st);
    WCHAR szLine[1200];
    if (FAILED(StringCchPrintfW(szLine, ARRAYSIZE(szLine),
                                L"%04u-%02u-%02u %02u:%02u:%02u.%03u [%lu:%lu] %ls\r\n",
                                st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond,
                                st.wMilliseconds, GetCurrentProcessId(), GetCurrentThreadId(), szMsg)))
    {
        // Truncated: still terminate the line.
        size_t cch = wcslen(szLine);
        if (cch >= 2)
        {
            szLine[cch - 2] = L'\r';
            szLine[cch - 1] = L'\n';
        }
    }

    char szUtf8[3600];
    int cb = WideCharToMultiByte(CP_UTF8, 0, szLine, -1, szUtf8, sizeof(szUtf8), nullptr, nullptr);
    if (cb <= 1)
    {
        return;
    }

    AcquireSRWLockExclusive(&g_logLock);
    WCHAR szDir[MAX_PATH];
    if (g_szLogDir[0])
    {
        (void)StringCchCopyW(szDir, ARRAYSIZE(szDir), g_szLogDir);
    }
    else
    {
        GetDefaultLogDir(szDir, ARRAYSIZE(szDir));
    }
    WCHAR szPath[MAX_PATH], szOld[MAX_PATH];
    if (szDir[0] &&
        SUCCEEDED(StringCchPrintfW(szPath, ARRAYSIZE(szPath), L"%ls\\cp.log", szDir)) &&
        SUCCEEDED(StringCchPrintfW(szOld, ARRAYSIZE(szOld), L"%ls\\cp.log.1", szDir)))
    {
        (void)CreateDirectoryW(szDir, nullptr);  // only succeeds if the parent exists (setup creates it)
        WIN32_FILE_ATTRIBUTE_DATA fad;
        if (GetFileAttributesExW(szPath, GetFileExInfoStandard, &fad) &&
            (fad.nFileSizeHigh != 0 || fad.nFileSizeLow > c_cbMaxLog))
        {
            (void)MoveFileExW(szPath, szOld, MOVEFILE_REPLACE_EXISTING);
        }
        HANDLE h = CreateFileW(szPath, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                               OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE)
        {
            DWORD cbWritten = 0;
            (void)WriteFile(h, szUtf8, static_cast<DWORD>(cb - 1), &cbWritten, nullptr);
            CloseHandle(h);
        }
    }
    ReleaseSRWLockExclusive(&g_logLock);
}

// ================================================================================================
// Configuration
// ================================================================================================
NhConfigState LoadConfig(_Out_ NoHelloConfig* pcfg)
{
    ZeroMemory(pcfg, sizeof(*pcfg));
    pcfg->timeoutSec = 10;
    pcfg->enabled = 1;

    bool fLoaded = false;
#ifdef NOHELLO_TESTHOST
    WCHAR szIni[MAX_PATH];
    if (GetTestIni(szIni, ARRAYSIZE(szIni)))
    {
        const WCHAR s[] = L"NoHello";
        GetPrivateProfileStringW(s, L"Username", L"", pcfg->username, ARRAYSIZE(pcfg->username), szIni);
        GetPrivateProfileStringW(s, L"Domain", L"", pcfg->domain, ARRAYSIZE(pcfg->domain), szIni);
        GetPrivateProfileStringW(s, L"PythonExe", L"", pcfg->pythonExe, ARRAYSIZE(pcfg->pythonExe), szIni);
        GetPrivateProfileStringW(s, L"EnginePath", L"", pcfg->enginePath, ARRAYSIZE(pcfg->enginePath), szIni);
        GetPrivateProfileStringW(s, L"DataDir", L"", pcfg->dataDir, ARRAYSIZE(pcfg->dataDir), szIni);
        pcfg->timeoutSec = GetPrivateProfileIntW(s, L"TimeoutSec", 10, szIni);
        pcfg->enabled = GetPrivateProfileIntW(s, L"Enabled", 1, szIni);
        StripTrailingBackslashes(pcfg->dataDir);
        if (pcfg->dataDir[0])
        {
            WCHAR szLogs[MAX_PATH];
            if (SUCCEEDED(StringCchPrintfW(szLogs, ARRAYSIZE(szLogs), L"%ls\\logs", pcfg->dataDir)))
            {
                (void)CreateDirectoryW(pcfg->dataDir, nullptr);
                NhSetLogDirectory(szLogs);
            }
        }
        NhLog(L"TEST MODE: config from %ls", szIni);
        fLoaded = true;
    }
#endif

    if (!fLoaded)
    {
        HKEY hk = nullptr;
        LSTATUS ls = RegOpenKeyExW(HKEY_LOCAL_MACHINE, c_szRegKey, 0, KEY_READ | KEY_WOW64_64KEY, &hk);
        if (ls != ERROR_SUCCESS)
        {
            NhLog(L"config: HKLM\\%ls not readable (%ld)", c_szRegKey, ls);
            return NhConfigState::NotSetUp;
        }
        ReadRegString(hk, L"Username", pcfg->username, ARRAYSIZE(pcfg->username));
        ReadRegString(hk, L"Domain", pcfg->domain, ARRAYSIZE(pcfg->domain));
        ReadRegString(hk, L"PythonExe", pcfg->pythonExe, ARRAYSIZE(pcfg->pythonExe));
        ReadRegString(hk, L"EnginePath", pcfg->enginePath, ARRAYSIZE(pcfg->enginePath));
        DWORD dw = 0;
        if (ReadRegDword(hk, L"TimeoutSec", &dw))
        {
            pcfg->timeoutSec = dw;
        }
        if (ReadRegDword(hk, L"Enabled", &dw))
        {
            pcfg->enabled = dw;
        }
        RegCloseKey(hk);
    }

    if (pcfg->timeoutSec < 3 || pcfg->timeoutSec > 60)
    {
        pcfg->timeoutSec = 10;
    }
    ResolveDomain(pcfg->domain, ARRAYSIZE(pcfg->domain));

    if (pcfg->enabled == 0)
    {
        NhLog(L"config: Enabled=0");
        return NhConfigState::Disabled;
    }
    if (!IsSafeArg(pcfg->username) || !IsSafeArg(pcfg->domain))
    {
        NhLog(L"config: Username/Domain missing or invalid");
        return NhConfigState::NotSetUp;
    }
    if (!IsSafeArg(pcfg->pythonExe) || !IsExistingFile(pcfg->pythonExe))
    {
        NhLog(L"config: PythonExe missing or not found: '%ls'", pcfg->pythonExe);
        return NhConfigState::NotSetUp;
    }
    if (!IsSafeArg(pcfg->enginePath) || !IsExistingFile(pcfg->enginePath))
    {
        NhLog(L"config: EnginePath missing or not found: '%ls'", pcfg->enginePath);
        return NhConfigState::NotSetUp;
    }
    if (pcfg->dataDir[0] && !IsSafeArg(pcfg->dataDir))
    {
        pcfg->dataDir[0] = L'\0';
    }
    return NhConfigState::Ok;
}

HRESULT RetrievePassword(_Out_writes_(cchBuf) PWSTR pszBuf, DWORD cchBuf)
{
    if (pszBuf == nullptr || cchBuf < 2)
    {
        return E_INVALIDARG;
    }
    pszBuf[0] = L'\0';

#ifdef NOHELLO_TESTHOST
    WCHAR szIni[MAX_PATH];
    if (GetTestIni(szIni, ARRAYSIZE(szIni)))
    {
        GetPrivateProfileStringW(L"NoHello", L"Password", L"", pszBuf, cchBuf, szIni);
        return pszBuf[0] ? S_OK : HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
    }
#endif

    LSA_OBJECT_ATTRIBUTES oa;
    ZeroMemory(&oa, sizeof(oa));
    LSA_HANDLE hPolicy = nullptr;
    NTSTATUS status = LsaOpenPolicy(nullptr, &oa, POLICY_GET_PRIVATE_INFORMATION, &hPolicy);
    if (!NT_SUCCESS(status))
    {
        return HRESULT_FROM_WIN32(LsaNtStatusToWinError(status));
    }

    LSA_UNICODE_STRING key;
    key.Buffer = const_cast<PWSTR>(c_szSecretName);
    key.Length = static_cast<USHORT>((ARRAYSIZE(c_szSecretName) - 1) * sizeof(WCHAR));
    key.MaximumLength = static_cast<USHORT>(ARRAYSIZE(c_szSecretName) * sizeof(WCHAR));

    PLSA_UNICODE_STRING pData = nullptr;
    status = LsaRetrievePrivateData(hPolicy, &key, &pData);
    LsaClose(hPolicy);
    if (!NT_SUCCESS(status))
    {
        return HRESULT_FROM_WIN32(LsaNtStatusToWinError(status));
    }
    if (pData == nullptr)
    {
        return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
    }

    HRESULT hr = S_OK;
    if (pData->Buffer == nullptr || pData->Length == 0)
    {
        hr = HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
    }
    else
    {
        size_t cch = pData->Length / sizeof(WCHAR);
        while (cch > 0 && pData->Buffer[cch - 1] == L'\0')  // tolerate a stored terminator
        {
            --cch;
        }
        if (cch == 0)
        {
            hr = HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
        }
        else if (cch >= cchBuf)
        {
            hr = HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
        }
        else
        {
            CopyMemory(pszBuf, pData->Buffer, cch * sizeof(WCHAR));
            pszBuf[cch] = L'\0';
        }
        SecureZeroMemory(pData->Buffer, pData->Length);
    }
    LsaFreeMemory(pData);
    return hr;
}

HRESULT LookupUserSid(PCWSTR pszDomain, PCWSTR pszUser, _Outptr_ PWSTR* ppszSid)
{
    *ppszSid = nullptr;
    WCHAR szQualified[520];
    HRESULT hr = StringCchPrintfW(szQualified, ARRAYSIZE(szQualified), L"%ls\\%ls", pszDomain, pszUser);
    if (FAILED(hr))
    {
        return hr;
    }
    BYTE rgbSid[SECURITY_MAX_SID_SIZE];
    DWORD cbSid = sizeof(rgbSid);
    WCHAR szRefDomain[256];
    DWORD cchRefDomain = ARRAYSIZE(szRefDomain);
    SID_NAME_USE use;
    if (!LookupAccountNameW(nullptr, szQualified, rgbSid, &cbSid, szRefDomain, &cchRefDomain, &use))
    {
        return HRESULT_FROM_WIN32(GetLastError());
    }
    PWSTR pszLocal = nullptr;
    if (!ConvertSidToStringSidW(rgbSid, &pszLocal))
    {
        return HRESULT_FROM_WIN32(GetLastError());
    }
    hr = CoTaskStrDup(pszLocal, ppszSid);
    LocalFree(pszLocal);
    return hr;
}

// ================================================================================================
// COM helpers
// ================================================================================================
HRESULT CoTaskStrDup(PCWSTR psz, _Outptr_ PWSTR* ppsz)
{
    *ppsz = nullptr;
    if (psz == nullptr)
    {
        return E_INVALIDARG;
    }
    size_t cch = wcslen(psz) + 1;
    PWSTR p = static_cast<PWSTR>(CoTaskMemAlloc(cch * sizeof(WCHAR)));
    if (p == nullptr)
    {
        return E_OUTOFMEMORY;
    }
    CopyMemory(p, psz, cch * sizeof(WCHAR));
    *ppsz = p;
    return S_OK;
}

HRESULT FieldDescriptorCoAllocCopy(const CREDENTIAL_PROVIDER_FIELD_DESCRIPTOR& rcpfd,
                                   _Outptr_ CREDENTIAL_PROVIDER_FIELD_DESCRIPTOR** ppcpfd)
{
    *ppcpfd = nullptr;
    CREDENTIAL_PROVIDER_FIELD_DESCRIPTOR* p =
        static_cast<CREDENTIAL_PROVIDER_FIELD_DESCRIPTOR*>(CoTaskMemAlloc(sizeof(*p)));
    if (p == nullptr)
    {
        return E_OUTOFMEMORY;
    }
    p->dwFieldID = rcpfd.dwFieldID;
    p->cpft = rcpfd.cpft;
    p->guidFieldType = rcpfd.guidFieldType;
    p->pszLabel = nullptr;
    HRESULT hr = S_OK;
    if (rcpfd.pszLabel)
    {
        hr = CoTaskStrDup(rcpfd.pszLabel, &p->pszLabel);
    }
    if (FAILED(hr))
    {
        CoTaskMemFree(p);
        return hr;
    }
    *ppcpfd = p;
    return S_OK;
}

// ================================================================================================
// Serialization
// ================================================================================================
HRESULT BuildKerbInteractiveUnlockLogon(CREDENTIAL_PROVIDER_USAGE_SCENARIO cpus,
                                        PCWSTR pszDomain, PCWSTR pszUser, PCWSTR pszPassword,
                                        _Outptr_result_bytebuffer_(*pcb) BYTE** prgb, _Out_ DWORD* pcb)
{
    *prgb = nullptr;
    *pcb = 0;
    if (!pszDomain || !pszUser || !pszPassword)
    {
        return E_INVALIDARG;
    }

    KERB_LOGON_SUBMIT_TYPE type;
    switch (cpus)
    {
    case CPUS_UNLOCK_WORKSTATION: type = KerbWorkstationUnlockLogon; break;
    case CPUS_LOGON:              type = KerbInteractiveLogon;       break;
    default:                      return E_INVALIDARG;
    }

    const size_t cbDomain = wcslen(pszDomain) * sizeof(WCHAR);
    const size_t cbUser = wcslen(pszUser) * sizeof(WCHAR);
    const size_t cbPassword = wcslen(pszPassword) * sizeof(WCHAR);
    if (cbDomain > 0xFFF0 || cbUser > 0xFFF0 || cbPassword > 0xFFF0)
    {
        return E_INVALIDARG;
    }
    const size_t cbTotal = sizeof(KERB_INTERACTIVE_UNLOCK_LOGON) + cbDomain + cbUser + cbPassword;

    BYTE* pb = static_cast<BYTE*>(CoTaskMemAlloc(cbTotal));
    if (pb == nullptr)
    {
        return E_OUTOFMEMORY;
    }
    ZeroMemory(pb, cbTotal);

    KERB_INTERACTIVE_UNLOCK_LOGON* pkiul = reinterpret_cast<KERB_INTERACTIVE_UNLOCK_LOGON*>(pb);
    KERB_INTERACTIVE_LOGON* pkil = &pkiul->Logon;
    pkil->MessageType = type;  // LogonId stays zero

    BYTE* pbNext = pb + sizeof(KERB_INTERACTIVE_UNLOCK_LOGON);
    PackString(pszDomain, cbDomain, pb, &pbNext, &pkil->LogonDomainName);
    PackString(pszUser, cbUser, pb, &pbNext, &pkil->UserName);
    PackString(pszPassword, cbPassword, pb, &pbNext, &pkil->Password);

    *prgb = pb;
    *pcb = static_cast<DWORD>(cbTotal);
    return S_OK;
}

HRESULT RetrieveNegotiateAuthPackage(_Out_ ULONG* pulAuthPackage)
{
    *pulAuthPackage = 0;
    HANDLE hLsa = nullptr;
    NTSTATUS status = LsaConnectUntrusted(&hLsa);
    if (!NT_SUCCESS(status))
    {
        return HRESULT_FROM_NT(status);
    }
    LSA_STRING name;
    name.Buffer = const_cast<PCHAR>(NEGOSSP_NAME_A);
    name.Length = static_cast<USHORT>(strlen(name.Buffer));
    name.MaximumLength = static_cast<USHORT>(name.Length + 1);
    ULONG ulPackage = 0;
    status = LsaLookupAuthenticationPackage(hLsa, &name, &ulPackage);
    LsaDeregisterLogonProcess(hLsa);
    if (!NT_SUCCESS(status))
    {
        return HRESULT_FROM_NT(status);
    }
    *pulAuthPackage = ulPackage;
    return S_OK;
}

// ================================================================================================
// Engine runner
// ================================================================================================
PCWSTR EngineResultName(EngineResult r)
{
    switch (r)
    {
    case EngineResult::Match:       return L"match";
    case EngineResult::NoMatch:     return L"nomatch";
    case EngineResult::NoCamera:    return L"nocamera";
    case EngineResult::NotEnrolled: return L"notenrolled";
    case EngineResult::Timeout:     return L"timeout(killed)";
    case EngineResult::Cancelled:   return L"cancelled";
    default:                        return L"error";
    }
}

EngineResult RunEngine(const NoHelloConfig& cfg, HANDLE hStop)
{
    WCHAR szCmd[2048];
    HRESULT hr = StringCchPrintfW(szCmd, ARRAYSIZE(szCmd),
                                  L"\"%ls\" -I -B \"%ls\" verify --user \"%ls\" --timeout %lu",
                                  cfg.pythonExe, cfg.enginePath, cfg.username, cfg.timeoutSec);
    if (SUCCEEDED(hr) && cfg.dataDir[0])
    {
        hr = StringCchPrintfW(szCmd + wcslen(szCmd), ARRAYSIZE(szCmd) - wcslen(szCmd),
                              L" --data-dir \"%ls\"", cfg.dataDir);
    }
    if (FAILED(hr))
    {
        NhLog(L"engine: command line too long");
        return EngineResult::Error;
    }

    WCHAR szWorkDir[MAX_PATH];
    if (FAILED(StringCchCopyW(szWorkDir, ARRAYSIZE(szWorkDir), cfg.enginePath)))
    {
        return EngineResult::Error;
    }
    PWSTR pszSlash = wcsrchr(szWorkDir, L'\\');
    if (pszSlash && pszSlash > szWorkDir + 2)
    {
        *pszSlash = L'\0';
    }
    else
    {
        szWorkDir[0] = L'\0';
    }

    HANDLE hJob = CreateJobObjectW(nullptr, nullptr);
    if (hJob)
    {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION li;
        ZeroMemory(&li, sizeof(li));
        li.BasicLimitInformation.LimitFlags =
            JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION;
        if (!SetInformationJobObject(hJob, JobObjectExtendedLimitInformation, &li, sizeof(li)))
        {
            NhLog(L"engine: SetInformationJobObject failed (%lu)", GetLastError());
        }
    }
    else
    {
        NhLog(L"engine: CreateJobObject failed (%lu)", GetLastError());
    }

    STARTUPINFOW si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));

    const ULONGLONG tStart = GetTickCount64();
    if (!CreateProcessW(cfg.pythonExe, szCmd, nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW | CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT, nullptr,
                        szWorkDir[0] ? szWorkDir : nullptr, &si, &pi))
    {
        NhLog(L"engine: CreateProcess failed (%lu)", GetLastError());
        if (hJob)
        {
            CloseHandle(hJob);
        }
        return EngineResult::Error;
    }

    bool fInJob = false;
    if (hJob)
    {
        fInJob = AssignProcessToJobObject(hJob, pi.hProcess) != FALSE;
        if (!fInJob)
        {
            NhLog(L"engine: AssignProcessToJobObject failed (%lu); continuing without job", GetLastError());
        }
    }

    EngineResult result = EngineResult::Error;
    bool fKill = false;
    if (ResumeThread(pi.hThread) == static_cast<DWORD>(-1))
    {
        NhLog(L"engine: ResumeThread failed (%lu)", GetLastError());
        fKill = true;
    }
    else
    {
        NhLog(L"engine: started pid %lu (user '%ls', timeout %lu s)", pi.dwProcessId, cfg.username, cfg.timeoutSec);
        HANDLE rgh[2] = { pi.hProcess, hStop };
        const DWORD dwCeiling = (cfg.timeoutSec + 5) * 1000;
        DWORD w = WaitForMultipleObjects(hStop ? 2 : 1, rgh, FALSE, dwCeiling);
        if (w == WAIT_OBJECT_0)
        {
            DWORD dwExit = 4;
            if (!GetExitCodeProcess(pi.hProcess, &dwExit))
            {
                dwExit = 4;
            }
            switch (dwExit)
            {
            case 0:  result = EngineResult::Match;       break;
            case 1:  result = EngineResult::NoMatch;     break;
            case 2:  result = EngineResult::NoCamera;    break;
            case 3:  result = EngineResult::NotEnrolled; break;
            default: result = EngineResult::Error;       break;
            }
            NhLog(L"engine: exit code %lu -> %ls (%llu ms)", dwExit, EngineResultName(result), GetTickCount64() - tStart);
        }
        else if (w == WAIT_OBJECT_0 + 1)
        {
            result = EngineResult::Cancelled;
            fKill = true;
            NhLog(L"engine: cancelled, killing");
        }
        else if (w == WAIT_TIMEOUT)
        {
            result = EngineResult::Timeout;
            fKill = true;
            NhLog(L"engine: hard ceiling %lu ms hit, killing", dwCeiling);
        }
        else
        {
            result = EngineResult::Error;
            fKill = true;
            NhLog(L"engine: wait failed (%lu)", GetLastError());
        }
    }

    if (fKill)
    {
        if (fInJob)
        {
            TerminateJobObject(hJob, 1);
        }
        else
        {
            TerminateProcess(pi.hProcess, 1);
        }
        (void)WaitForSingleObject(pi.hProcess, 2000);
    }

    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (hJob)
    {
        CloseHandle(hJob);  // KILL_ON_JOB_CLOSE reaps any children the engine left behind
    }
    return result;
}
