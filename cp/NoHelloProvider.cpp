// NoHello credential provider. Structure follows SampleV2Provider; behaviour per docs/CONTRACT.md.
// All methods are called on LogonUI's thread. Never filters other providers.
#include "NoHelloProvider.h"

CNoHelloProvider::CNoHelloProvider()
    : m_cRef(1), m_cpus(CPUS_INVALID), m_pCredential(nullptr)
{
    DllAddRef();
}

CNoHelloProvider::~CNoHelloProvider()
{
    _ReleaseCredential();
    DllRelease();
}

HRESULT CNoHelloProvider::CreateInstance(_In_ REFIID riid, _COM_Outptr_ void** ppv)
{
    if (ppv == nullptr)
    {
        return E_POINTER;
    }
    *ppv = nullptr;
    CNoHelloProvider* p = new (std::nothrow) CNoHelloProvider();
    if (p == nullptr)
    {
        return E_OUTOFMEMORY;
    }
    HRESULT hr = p->QueryInterface(riid, ppv);
    p->Release();
    return hr;
}

void CNoHelloProvider::_ReleaseCredential()
{
    if (m_pCredential)
    {
        m_pCredential->SetProviderEvents(nullptr, 0);
        m_pCredential->StopScan();
        m_pCredential->Release();
        m_pCredential = nullptr;
    }
}

// ---- IUnknown ---------------------------------------------------------------------------------
IFACEMETHODIMP_(ULONG) CNoHelloProvider::AddRef()
{
    return static_cast<ULONG>(InterlockedIncrement(&m_cRef));
}

IFACEMETHODIMP_(ULONG) CNoHelloProvider::Release()
{
    LONG cRef = InterlockedDecrement(&m_cRef);
    if (cRef == 0)
    {
        delete this;
    }
    return static_cast<ULONG>(cRef);
}

IFACEMETHODIMP CNoHelloProvider::QueryInterface(_In_ REFIID riid, _COM_Outptr_ void** ppv)
{
    if (ppv == nullptr)
    {
        return E_POINTER;
    }
    *ppv = nullptr;
    if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_ICredentialProvider))
    {
        *ppv = static_cast<ICredentialProvider*>(this);
    }
    else if (IsEqualIID(riid, IID_ICredentialProviderSetUserArray))
    {
        *ppv = static_cast<ICredentialProviderSetUserArray*>(this);
    }
    else
    {
        return E_NOINTERFACE;
    }
    AddRef();
    return S_OK;
}

// ---- ICredentialProvider ----------------------------------------------------------------------
IFACEMETHODIMP CNoHelloProvider::SetUsageScenario(CREDENTIAL_PROVIDER_USAGE_SCENARIO cpus, DWORD dwFlags)
{
    UNREFERENCED_PARAMETER(dwFlags);
    switch (cpus)
    {
    case CPUS_LOGON:
    case CPUS_UNLOCK_WORKSTATION:
        break;
    case CPUS_CHANGE_PASSWORD:
    case CPUS_CREDUI:
        return E_NOTIMPL;
    default:
        return E_INVALIDARG;
    }

    _ReleaseCredential();
    m_cpus = cpus;
    NhLog(L"provider: SetUsageScenario(%ls)", cpus == CPUS_LOGON ? L"LOGON" : L"UNLOCK");

    NoHelloConfig cfg;
    NhConfigState state = LoadConfig(&cfg);
    if (state == NhConfigState::Disabled)
    {
        return S_OK;  // no tile at all
    }

    PWSTR pszSid = nullptr;
    HRESULT hr = S_OK;
    if (cfg.username[0] && cfg.domain[0])
    {
        hr = LookupUserSid(cfg.domain, cfg.username, &pszSid);
        if (FAILED(hr))
        {
            NhLog(L"provider: SID lookup for %ls\\%ls failed 0x%08lx", cfg.domain, cfg.username, hr);
        }
    }
    if (pszSid == nullptr)
    {
        // Without a SID the tile would show up as a stray "Other user" tile; show nothing instead.
        NhLog(L"provider: no usable user configured; not enumerating a tile");
        return S_OK;
    }

    bool fSetUp = (state == NhConfigState::Ok);
    if (fSetUp)
    {
        WCHAR szPassword[257];
        hr = RetrievePassword(szPassword, ARRAYSIZE(szPassword));
        SecureZeroMemory(szPassword, sizeof(szPassword));
        if (FAILED(hr))
        {
            NhLog(L"provider: stored password unavailable (0x%08lx)", hr);
            fSetUp = false;
        }
    }

    hr = CNoHelloCredential::CreateInstance(cpus, cfg, fSetUp, pszSid, &m_pCredential);
    CoTaskMemFree(pszSid);
    if (FAILED(hr))
    {
        NhLog(L"provider: credential creation failed 0x%08lx", hr);
        m_pCredential = nullptr;
        return S_OK;  // degrade to "no tile" rather than failing the provider
    }
    NhLog(L"provider: tile ready (setUp=%d)", fSetUp ? 1 : 0);
    return S_OK;
}

IFACEMETHODIMP CNoHelloProvider::SetSerialization(_In_ const CREDENTIAL_PROVIDER_CREDENTIAL_SERIALIZATION*)
{
    return E_NOTIMPL;
}

IFACEMETHODIMP CNoHelloProvider::Advise(_In_ ICredentialProviderEvents* pcpe, _In_ UINT_PTR upAdviseContext)
{
    if (m_pCredential)
    {
        m_pCredential->SetProviderEvents(pcpe, upAdviseContext);
        if (NhIsLogonFailed())
        {
            NhLog(L"provider: previous NoHello sign-in failed; auto scan suppressed (Retry still works)");
        }
        else if (!m_pCredential->IsAutoScanDone())
        {
            HRESULT hr = m_pCredential->StartScan();
            if (FAILED(hr) && hr != E_UNEXPECTED)
            {
                NhLog(L"provider: auto scan failed to start 0x%08lx", hr);
            }
        }
    }
    return S_OK;
}

IFACEMETHODIMP CNoHelloProvider::UnAdvise()
{
    if (m_pCredential)
    {
        m_pCredential->SetProviderEvents(nullptr, 0);
        m_pCredential->StopScan();
    }
    return S_OK;
}

IFACEMETHODIMP CNoHelloProvider::GetFieldDescriptorCount(_Out_ DWORD* pdwCount)
{
    if (pdwCount == nullptr)
    {
        return E_POINTER;
    }
    *pdwCount = NHFI_NUM_FIELDS;
    return S_OK;
}

IFACEMETHODIMP CNoHelloProvider::GetFieldDescriptorAt(DWORD dwIndex,
                                                      _Outptr_result_nullonfailure_ CREDENTIAL_PROVIDER_FIELD_DESCRIPTOR** ppcpfd)
{
    if (ppcpfd == nullptr)
    {
        return E_POINTER;
    }
    *ppcpfd = nullptr;
    if (dwIndex >= NHFI_NUM_FIELDS)
    {
        return E_INVALIDARG;
    }
    return FieldDescriptorCoAllocCopy(s_rgCredProvFieldDescriptors[dwIndex], ppcpfd);
}

IFACEMETHODIMP CNoHelloProvider::GetCredentialCount(_Out_ DWORD* pdwCount, _Out_ DWORD* pdwDefault,
                                                    _Out_ BOOL* pbAutoLogonWithDefault)
{
    if (pdwCount == nullptr || pdwDefault == nullptr || pbAutoLogonWithDefault == nullptr)
    {
        return E_POINTER;
    }
    *pdwCount = m_pCredential ? 1 : 0;
    *pdwDefault = CREDENTIAL_PROVIDER_NO_DEFAULT;
    *pbAutoLogonWithDefault = FALSE;
    if (m_pCredential && m_pCredential->IsReady())
    {
        *pdwDefault = 0;
        *pbAutoLogonWithDefault = TRUE;
    }
    return S_OK;
}

IFACEMETHODIMP CNoHelloProvider::GetCredentialAt(DWORD dwIndex,
                                                 _Outptr_result_nullonfailure_ ICredentialProviderCredential** ppcpc)
{
    if (ppcpc == nullptr)
    {
        return E_POINTER;
    }
    *ppcpc = nullptr;
    if (dwIndex != 0 || m_pCredential == nullptr)
    {
        return E_INVALIDARG;
    }
    return m_pCredential->QueryInterface(IID_ICredentialProviderCredential, reinterpret_cast<void**>(ppcpc));
}

// ---- ICredentialProviderSetUserArray ----------------------------------------------------------
IFACEMETHODIMP CNoHelloProvider::SetUserArray(_In_ ICredentialProviderUserArray* users)
{
    // Implementing this interface is what makes LogonUI honour ICredentialProviderCredential2::
    // GetUserSid. We only ever expose the single configured user, so the array is just logged.
    DWORD dwCount = 0;
    if (users && SUCCEEDED(users->GetCount(&dwCount)))
    {
        NhLog(L"provider: SetUserArray (%lu users)", dwCount);
    }
    return S_OK;
}
