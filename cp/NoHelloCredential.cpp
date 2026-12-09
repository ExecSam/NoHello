// NoHello credential. Structure follows SampleV2Credential; behaviour per docs/CONTRACT.md.
//
// Threading: LogonUI calls every COM method on its (STA) UI thread. The scan runs on a worker
// thread that holds a COM reference on this object plus a module reference (released with
// FreeLibraryAndExitThread), so neither the object nor the DLL can disappear underneath it even
// if a join times out. All mutable state is guarded by m_cs; callbacks into LogonUI are always
// made *outside* the lock.
#include "NoHelloCredential.h"
#include "resource.h"

namespace
{
const ULONGLONG c_msReadyLifetime = 60 * 1000;  // a match is only good for this long
const DWORD     c_msJoinTimeout   = 5000;

struct ScanThreadParam
{
    CNoHelloCredential* pcred;
    HMODULE             hmod;
};

PCWSTR StatusForResult(EngineResult r)
{
    switch (r)
    {
    case EngineResult::Match:       return NH_TEXT_MATCH;
    case EngineResult::NoMatch:     return NH_TEXT_NOMATCH;
    case EngineResult::Timeout:     return NH_TEXT_NOMATCH;
    case EngineResult::NoCamera:    return NH_TEXT_NOCAMERA;
    case EngineResult::NotEnrolled: return NH_TEXT_NOTENROLLED;
    default:                        return NH_TEXT_ERROR;
    }
}
}  // namespace

CNoHelloCredential::CNoHelloCredential()
    : m_cRef(1),
      m_cpus(CPUS_INVALID),
      m_fSetUp(false),
      m_pCredEvents(nullptr),
      m_pProvEvents(nullptr),
      m_upAdviseContext(0),
      m_hStop(nullptr),
      m_hThread(nullptr),
      m_fScanning(false),
      m_fReady(false),
      m_tReady(0),
      m_fAutoScanDone(false)
{
    DllAddRef();
    InitializeCriticalSection(&m_cs);
    ZeroMemory(&m_cfg, sizeof(m_cfg));
    m_szSid[0] = L'\0';
    m_szStatus[0] = L'\0';
}

CNoHelloCredential::~CNoHelloCredential()
{
    // A running worker holds a reference, so by the time we get here it has finished its work
    // (we may be running on the worker itself during its final Release).
    if (m_hThread)
    {
        CloseHandle(m_hThread);
    }
    if (m_hStop)
    {
        CloseHandle(m_hStop);
    }
    if (m_pCredEvents)
    {
        m_pCredEvents->Release();
    }
    if (m_pProvEvents)
    {
        m_pProvEvents->Release();
    }
    DeleteCriticalSection(&m_cs);
    DllRelease();
}

HRESULT CNoHelloCredential::CreateInstance(CREDENTIAL_PROVIDER_USAGE_SCENARIO cpus, const NoHelloConfig& cfg,
                                           bool fSetUp, PCWSTR pszUserSid, _Outptr_ CNoHelloCredential** ppcred)
{
    *ppcred = nullptr;
    CNoHelloCredential* p = new (std::nothrow) CNoHelloCredential();
    if (p == nullptr)
    {
        return E_OUTOFMEMORY;
    }
    HRESULT hr = p->_Initialize(cpus, cfg, fSetUp, pszUserSid);
    if (FAILED(hr))
    {
        p->Release();
        return hr;
    }
    *ppcred = p;
    return S_OK;
}

HRESULT CNoHelloCredential::_Initialize(CREDENTIAL_PROVIDER_USAGE_SCENARIO cpus, const NoHelloConfig& cfg,
                                        bool fSetUp, PCWSTR pszUserSid)
{
    m_hStop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (m_hStop == nullptr)
    {
        return HRESULT_FROM_WIN32(GetLastError());
    }
    HRESULT hr = StringCchCopyW(m_szSid, ARRAYSIZE(m_szSid), pszUserSid ? pszUserSid : L"");
    if (FAILED(hr))
    {
        return hr;
    }
    m_cpus = cpus;
    m_cfg = cfg;
    m_fSetUp = fSetUp;
    PCWSTR pszStatus = !fSetUp ? NH_TEXT_NOTSETUP : (NhIsLogonFailed() ? NH_TEXT_LOGONFAILED : NH_TEXT_IDLE);
    return StringCchCopyW(m_szStatus, ARRAYSIZE(m_szStatus), pszStatus);
}

// ---- IUnknown ---------------------------------------------------------------------------------
IFACEMETHODIMP_(ULONG) CNoHelloCredential::AddRef()
{
    return static_cast<ULONG>(InterlockedIncrement(&m_cRef));
}

IFACEMETHODIMP_(ULONG) CNoHelloCredential::Release()
{
    LONG cRef = InterlockedDecrement(&m_cRef);
    if (cRef == 0)
    {
        delete this;
    }
    return static_cast<ULONG>(cRef);
}

IFACEMETHODIMP CNoHelloCredential::QueryInterface(_In_ REFIID riid, _COM_Outptr_ void** ppv)
{
    if (ppv == nullptr)
    {
        return E_POINTER;
    }
    *ppv = nullptr;
    if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_ICredentialProviderCredential) ||
        IsEqualIID(riid, IID_ICredentialProviderCredential2))
    {
        *ppv = static_cast<ICredentialProviderCredential2*>(this);
        AddRef();
        return S_OK;
    }
    return E_NOINTERFACE;
}

// ---- state helpers ----------------------------------------------------------------------------
bool CNoHelloCredential::_IsReadyLocked() const
{
    return m_fReady && (GetTickCount64() - m_tReady) < c_msReadyLifetime;
}

bool CNoHelloCredential::IsReady()
{
    EnterCriticalSection(&m_cs);
    bool f = _IsReadyLocked();
    LeaveCriticalSection(&m_cs);
    return f;
}

bool CNoHelloCredential::IsAutoScanDone()
{
    EnterCriticalSection(&m_cs);
    bool f = m_fAutoScanDone;
    LeaveCriticalSection(&m_cs);
    return f;
}

void CNoHelloCredential::_SetStatus(PCWSTR pszStatus)
{
    ICredentialProviderCredentialEvents* pEvents = nullptr;
    EnterCriticalSection(&m_cs);
    (void)StringCchCopyW(m_szStatus, ARRAYSIZE(m_szStatus), pszStatus);
    if (m_pCredEvents)
    {
        pEvents = m_pCredEvents;
        pEvents->AddRef();
    }
    LeaveCriticalSection(&m_cs);

    if (pEvents)
    {
        HRESULT hr = pEvents->SetFieldString(this, NHFI_STATUS, pszStatus);
        if (FAILED(hr))
        {
            NhLog(L"cred: SetFieldString failed 0x%08lx", hr);
        }
        pEvents->Release();
    }
}

void CNoHelloCredential::SetProviderEvents(ICredentialProviderEvents* pcpe, UINT_PTR upAdviseContext)
{
    ICredentialProviderEvents* pOld = nullptr;
    EnterCriticalSection(&m_cs);
    pOld = m_pProvEvents;
    m_pProvEvents = pcpe;
    if (m_pProvEvents)
    {
        m_pProvEvents->AddRef();
    }
    m_upAdviseContext = upAdviseContext;
    LeaveCriticalSection(&m_cs);
    if (pOld)
    {
        pOld->Release();
    }
}

// ---- scan worker ------------------------------------------------------------------------------
HRESULT CNoHelloCredential::StartScan()
{
    if (!m_fSetUp)
    {
        return E_UNEXPECTED;
    }

    EnterCriticalSection(&m_cs);
    if (m_hThread)
    {
        if (WaitForSingleObject(m_hThread, 0) == WAIT_TIMEOUT)
        {
            if (m_fScanning)
            {
                LeaveCriticalSection(&m_cs);
                return S_FALSE;  // a scan is already running
            }
            // Previous worker has finished its work and is just exiting; give it a moment.
            // (m_hThread is only changed on this thread, so h stays valid while unlocked.)
            HANDLE h = m_hThread;
            LeaveCriticalSection(&m_cs);
            (void)WaitForSingleObject(h, 2000);
            EnterCriticalSection(&m_cs);
            if (m_hThread != h || WaitForSingleObject(h, 0) == WAIT_TIMEOUT)
            {
                LeaveCriticalSection(&m_cs);
                return S_FALSE;
            }
        }
        CloseHandle(m_hThread);
        m_hThread = nullptr;
    }

    HRESULT hr = S_OK;
    ScanThreadParam* pParam = new (std::nothrow) ScanThreadParam;
    HMODULE hmod = nullptr;
    if (pParam == nullptr)
    {
        hr = E_OUTOFMEMORY;
    }
    else if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                                 reinterpret_cast<LPCWSTR>(&CNoHelloCredential::s_ScanThreadProc), &hmod))
    {
        hr = HRESULT_FROM_WIN32(GetLastError());
    }
    else
    {
        ResetEvent(m_hStop);
        m_fReady = false;
        m_fScanning = true;
        pParam->pcred = this;
        pParam->hmod = hmod;
        AddRef();  // owned by the worker
        m_hThread = CreateThread(nullptr, 0, s_ScanThreadProc, pParam, 0, nullptr);
        if (m_hThread == nullptr)
        {
            hr = HRESULT_FROM_WIN32(GetLastError());
            m_fScanning = false;
            InterlockedDecrement(&m_cRef);  // caller still holds a ref; cannot reach zero
            FreeLibrary(hmod);
        }
        else
        {
            pParam = nullptr;  // owned by the worker now
        }
    }
    LeaveCriticalSection(&m_cs);

    delete pParam;
    if (FAILED(hr))
    {
        NhLog(L"cred: StartScan failed 0x%08lx", hr);
        _SetStatus(NH_TEXT_ERROR);
    }
    return hr;
}

void CNoHelloCredential::StopScan()
{
    EnterCriticalSection(&m_cs);
    HANDLE hThread = m_hThread;
    if (m_hStop)
    {
        SetEvent(m_hStop);
    }
    LeaveCriticalSection(&m_cs);

    if (hThread)
    {
        // StartScan/StopScan only ever run on the LogonUI thread, so hThread stays valid here.
        DWORD w = WaitForSingleObject(hThread, c_msJoinTimeout);
        if (w != WAIT_OBJECT_0)
        {
            // The worker keeps its own object + module references, so leaving it is safe.
            NhLog(L"cred: worker did not stop within %lu ms (wait=%lu)", c_msJoinTimeout, w);
        }
        else
        {
            EnterCriticalSection(&m_cs);
            if (m_hThread == hThread)
            {
                CloseHandle(m_hThread);
                m_hThread = nullptr;
            }
            LeaveCriticalSection(&m_cs);
        }
    }
}

DWORD WINAPI CNoHelloCredential::s_ScanThreadProc(LPVOID pv)
{
    ScanThreadParam* pParam = static_cast<ScanThreadParam*>(pv);
    CNoHelloCredential* pcred = pParam->pcred;
    HMODULE hmod = pParam->hmod;
    delete pParam;

    pcred->_ScanThread();
    pcred->Release();
    FreeLibraryAndExitThread(hmod, 0);
}

void CNoHelloCredential::_ScanThread()
{
    _SetStatus(NH_TEXT_SCANNING);

    EngineResult r = RunEngine(m_cfg, m_hStop);

    ICredentialProviderEvents* pProvEvents = nullptr;
    UINT_PTR upContext = 0;
    EnterCriticalSection(&m_cs);
    // Read under m_cs: StopScan signals m_hStop while holding it, so a stop can't slip in between.
    bool fStopped = WaitForSingleObject(m_hStop, 0) == WAIT_OBJECT_0;
    m_fScanning = false;
    if (r != EngineResult::Cancelled)
    {
        m_fAutoScanDone = true;
    }
    if (r == EngineResult::Match && !fStopped)
    {
        m_fReady = true;
        m_tReady = GetTickCount64();
        if (m_pProvEvents)
        {
            pProvEvents = m_pProvEvents;
            pProvEvents->AddRef();
            upContext = m_upAdviseContext;
        }
    }
    LeaveCriticalSection(&m_cs);

    NhLog(L"cred: scan finished: %ls", EngineResultName(r));
    if (r == EngineResult::Cancelled || fStopped)
    {
        if (pProvEvents)
        {
            pProvEvents->Release();
        }
        return;
    }

    _SetStatus(StatusForResult(r));

    if (pProvEvents)
    {
        HRESULT hr = pProvEvents->CredentialsChanged(upContext);
        NhLog(L"cred: CredentialsChanged -> 0x%08lx", hr);
        pProvEvents->Release();
    }
}

// ---- ICredentialProviderCredential --------------------------------------------------------------
IFACEMETHODIMP CNoHelloCredential::Advise(_In_ ICredentialProviderCredentialEvents* pcpce)
{
    ICredentialProviderCredentialEvents* pOld = nullptr;
    EnterCriticalSection(&m_cs);
    pOld = m_pCredEvents;
    m_pCredEvents = pcpce;
    if (m_pCredEvents)
    {
        m_pCredEvents->AddRef();
    }
    LeaveCriticalSection(&m_cs);
    if (pOld)
    {
        pOld->Release();
    }
    return S_OK;
}

IFACEMETHODIMP CNoHelloCredential::UnAdvise()
{
    ICredentialProviderCredentialEvents* pOld = nullptr;
    EnterCriticalSection(&m_cs);
    pOld = m_pCredEvents;
    m_pCredEvents = nullptr;
    LeaveCriticalSection(&m_cs);
    if (pOld)
    {
        pOld->Release();
    }
    return S_OK;
}

IFACEMETHODIMP CNoHelloCredential::SetSelected(_Out_ BOOL* pbAutoLogon)
{
    if (pbAutoLogon == nullptr)
    {
        return E_POINTER;
    }
    *pbAutoLogon = IsReady() ? TRUE : FALSE;
    return S_OK;
}

IFACEMETHODIMP CNoHelloCredential::SetDeselected()
{
    return S_OK;
}

IFACEMETHODIMP CNoHelloCredential::GetFieldState(DWORD dwFieldID, _Out_ CREDENTIAL_PROVIDER_FIELD_STATE* pcpfs,
                                                 _Out_ CREDENTIAL_PROVIDER_FIELD_INTERACTIVE_STATE* pcpfis)
{
    if (pcpfs == nullptr || pcpfis == nullptr)
    {
        return E_POINTER;
    }
    if (dwFieldID >= NHFI_NUM_FIELDS)
    {
        *pcpfs = CPFS_HIDDEN;
        *pcpfis = CPFIS_NONE;
        return E_INVALIDARG;
    }
    *pcpfs = s_rgFieldStatePairs[dwFieldID].cpfs;
    *pcpfis = s_rgFieldStatePairs[dwFieldID].cpfis;
    if (dwFieldID == NHFI_RETRY && !m_fSetUp)
    {
        *pcpfs = CPFS_HIDDEN;
    }
    return S_OK;
}

IFACEMETHODIMP CNoHelloCredential::GetStringValue(DWORD dwFieldID, _Outptr_result_nullonfailure_ PWSTR* ppsz)
{
    if (ppsz == nullptr)
    {
        return E_POINTER;
    }
    *ppsz = nullptr;
    switch (dwFieldID)
    {
    case NHFI_LARGE_TEXT:
        return CoTaskStrDup(NH_TEXT_TITLE, ppsz);
    case NHFI_RETRY:
        return CoTaskStrDup(NH_TEXT_RETRY, ppsz);
    case NHFI_STATUS:
    {
        WCHAR sz[ARRAYSIZE(m_szStatus)];
        EnterCriticalSection(&m_cs);
        (void)StringCchCopyW(sz, ARRAYSIZE(sz), m_szStatus);
        LeaveCriticalSection(&m_cs);
        return CoTaskStrDup(sz, ppsz);
    }
    default:
        return E_INVALIDARG;
    }
}

IFACEMETHODIMP CNoHelloCredential::GetBitmapValue(DWORD dwFieldID, _Outptr_result_nullonfailure_ HBITMAP* phbmp)
{
    if (phbmp == nullptr)
    {
        return E_POINTER;
    }
    *phbmp = nullptr;
    if (dwFieldID != NHFI_TILEIMAGE)
    {
        return E_INVALIDARG;
    }
    HBITMAP hbmp = static_cast<HBITMAP>(
        LoadImageW(HINST_THISDLL, MAKEINTRESOURCEW(IDB_TILE_IMAGE), IMAGE_BITMAP, 0, 0, LR_CREATEDIBSECTION));
    if (hbmp == nullptr)
    {
        return HRESULT_FROM_WIN32(GetLastError());
    }
    *phbmp = hbmp;  // LogonUI owns it now
    return S_OK;
}

IFACEMETHODIMP CNoHelloCredential::GetCheckboxValue(DWORD, _Out_ BOOL* pbChecked,
                                                    _Outptr_result_nullonfailure_ PWSTR* ppszLabel)
{
    if (pbChecked)
    {
        *pbChecked = FALSE;
    }
    if (ppszLabel)
    {
        *ppszLabel = nullptr;
    }
    return E_NOTIMPL;
}

IFACEMETHODIMP CNoHelloCredential::GetComboBoxValueCount(DWORD, _Out_ DWORD* pcItems,
                                                         _Deref_out_range_(<, *pcItems) _Out_ DWORD* pdwSelectedItem)
{
    if (pcItems)
    {
        *pcItems = 0;
    }
    if (pdwSelectedItem)
    {
        *pdwSelectedItem = 0;
    }
    return E_NOTIMPL;
}

IFACEMETHODIMP CNoHelloCredential::GetComboBoxValueAt(DWORD, DWORD, _Outptr_result_nullonfailure_ PWSTR* ppszItem)
{
    if (ppszItem)
    {
        *ppszItem = nullptr;
    }
    return E_NOTIMPL;
}

IFACEMETHODIMP CNoHelloCredential::GetSubmitButtonValue(DWORD, _Out_ DWORD* pdwAdjacentTo)
{
    if (pdwAdjacentTo)
    {
        *pdwAdjacentTo = 0;
    }
    return E_NOTIMPL;
}

IFACEMETHODIMP CNoHelloCredential::SetStringValue(DWORD, _In_ PCWSTR)
{
    return E_NOTIMPL;
}

IFACEMETHODIMP CNoHelloCredential::SetCheckboxValue(DWORD, BOOL)
{
    return E_NOTIMPL;
}

IFACEMETHODIMP CNoHelloCredential::SetComboBoxSelectedValue(DWORD, DWORD)
{
    return E_NOTIMPL;
}

IFACEMETHODIMP CNoHelloCredential::CommandLinkClicked(DWORD dwFieldID)
{
    if (dwFieldID != NHFI_RETRY)
    {
        return E_INVALIDARG;
    }
    if (!m_fSetUp)
    {
        return E_UNEXPECTED;
    }
    NhLog(L"cred: Retry clicked");
    HRESULT hr = StartScan();
    return FAILED(hr) ? hr : S_OK;
}

IFACEMETHODIMP CNoHelloCredential::GetSerialization(_Out_ CREDENTIAL_PROVIDER_GET_SERIALIZATION_RESPONSE* pcpgsr,
                                                    _Out_ CREDENTIAL_PROVIDER_CREDENTIAL_SERIALIZATION* pcpcs,
                                                    _Outptr_result_maybenull_ PWSTR* ppszOptionalStatusText,
                                                    _Out_ CREDENTIAL_PROVIDER_STATUS_ICON* pcpsiOptionalStatusIcon)
{
    if (pcpgsr == nullptr || pcpcs == nullptr || ppszOptionalStatusText == nullptr || pcpsiOptionalStatusIcon == nullptr)
    {
        return E_POINTER;
    }
    *pcpgsr = CPGSR_NO_CREDENTIAL_NOT_FINISHED;
    ZeroMemory(pcpcs, sizeof(*pcpcs));
    *ppszOptionalStatusText = nullptr;
    *pcpsiOptionalStatusIcon = CPSI_NONE;

    // Consume the match: one attempt per successful scan, never a loop.
    EnterCriticalSection(&m_cs);
    bool fReady = _IsReadyLocked();
    m_fReady = false;
    LeaveCriticalSection(&m_cs);

    if (!fReady)
    {
        NhLog(L"cred: GetSerialization without a fresh match -> not finished");
        return S_OK;
    }

    WCHAR szPassword[257];  // PWLEN + 1
    szPassword[0] = L'\0';
    HRESULT hr = RetrievePassword(szPassword, ARRAYSIZE(szPassword));
    BYTE* rgb = nullptr;
    DWORD cb = 0;
    if (SUCCEEDED(hr))
    {
        hr = BuildKerbInteractiveUnlockLogon(m_cpus, m_cfg.domain, m_cfg.username, szPassword, &rgb, &cb);
    }
    SecureZeroMemory(szPassword, sizeof(szPassword));

    ULONG ulAuthPackage = 0;
    if (SUCCEEDED(hr))
    {
        hr = RetrieveNegotiateAuthPackage(&ulAuthPackage);
    }

    if (SUCCEEDED(hr))
    {
        pcpcs->ulAuthenticationPackage = ulAuthPackage;
        pcpcs->clsidCredentialProvider = CLSID_NoHelloProvider;
        pcpcs->cbSerialization = cb;
        pcpcs->rgbSerialization = rgb;  // LogonUI frees with CoTaskMemFree
        *pcpgsr = CPGSR_RETURN_CREDENTIAL_FINISHED;
        NhLog(L"cred: serialization returned (%ls\\%ls, %lu bytes)", m_cfg.domain, m_cfg.username, cb);
        return S_OK;
    }

    if (rgb)
    {
        SecureZeroMemory(rgb, cb);
        CoTaskMemFree(rgb);
    }
    NhLog(L"cred: GetSerialization failed 0x%08lx", hr);
    NhSetLogonFailed(true);
    _SetStatus(NH_TEXT_LOGONFAILED);
    *pcpgsr = CPGSR_NO_CREDENTIAL_FINISHED;
    if (SUCCEEDED(CoTaskStrDup(NH_TEXT_LOGONFAILED, ppszOptionalStatusText)))
    {
        *pcpsiOptionalStatusIcon = CPSI_ERROR;
    }
    return S_OK;
}

IFACEMETHODIMP CNoHelloCredential::ReportResult(NTSTATUS ntsStatus, NTSTATUS ntsSubstatus,
                                                _Outptr_result_maybenull_ PWSTR* ppszOptionalStatusText,
                                                _Out_ CREDENTIAL_PROVIDER_STATUS_ICON* pcpsiOptionalStatusIcon)
{
    if (ppszOptionalStatusText)
    {
        *ppszOptionalStatusText = nullptr;
    }
    if (pcpsiOptionalStatusIcon)
    {
        *pcpsiOptionalStatusIcon = CPSI_NONE;
    }
    NhLog(L"cred: ReportResult status=0x%08lx sub=0x%08lx", static_cast<ULONG>(ntsStatus), static_cast<ULONG>(ntsSubstatus));

    EnterCriticalSection(&m_cs);
    m_fReady = false;
    LeaveCriticalSection(&m_cs);

    if (!NT_SUCCESS(ntsStatus))
    {
        // Show the failure; do not auto-retry (user can click Retry or use password/PIN).
        // The process-wide flag also stops auto-scan in credentials LogonUI creates later, so a
        // stale stored password cannot loop scan -> logon failure -> scan into an account lockout.
        NhSetLogonFailed(true);
        _SetStatus(NH_TEXT_LOGONFAILED);
    }
    else
    {
        NhSetLogonFailed(false);
    }
    return S_OK;
}

// ---- ICredentialProviderCredential2 -----------------------------------------------------------
IFACEMETHODIMP CNoHelloCredential::GetUserSid(_Outptr_result_nullonfailure_ PWSTR* ppszSid)
{
    if (ppszSid == nullptr)
    {
        return E_POINTER;
    }
    *ppszSid = nullptr;
    if (m_szSid[0] == L'\0')
    {
        return E_UNEXPECTED;
    }
    return CoTaskStrDup(m_szSid, ppszSid);
}
