// NoHello credential provider - DLL entry points and class factory (pattern from SampleV2 Dll.cpp).
#include "NoHelloProvider.h"

// {6B1E4D8A-3C2F-4E7B-9A51-0D2C8F1E7A43}
const CLSID CLSID_NoHelloProvider = { 0x6b1e4d8a, 0x3c2f, 0x4e7b, { 0x9a, 0x51, 0x0d, 0x2c, 0x8f, 0x1e, 0x7a, 0x43 } };

HINSTANCE g_hinst = nullptr;
static LONG g_cRef = 0;
static volatile LONG g_fLogonFailed = 0;

void NhSetLogonFailed(bool fFailed)
{
    if (fFailed)
    {
        // Pin the module so the flag cannot be lost to an unload/reload inside this LogonUI.
        HMODULE hmod = nullptr;
        (void)GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                                 reinterpret_cast<LPCWSTR>(&NhSetLogonFailed), &hmod);
    }
    InterlockedExchange(&g_fLogonFailed, fFailed ? 1 : 0);
}

bool NhIsLogonFailed()
{
    return InterlockedCompareExchange(&g_fLogonFailed, 0, 0) != 0;
}

void DllAddRef()
{
    InterlockedIncrement(&g_cRef);
}

void DllRelease()
{
    InterlockedDecrement(&g_cRef);
}

namespace
{
class CClassFactory final : public IClassFactory
{
public:
    CClassFactory() : m_cRef(1) { DllAddRef(); }

    IFACEMETHODIMP QueryInterface(_In_ REFIID riid, _COM_Outptr_ void** ppv) override
    {
        if (ppv == nullptr)
        {
            return E_POINTER;
        }
        *ppv = nullptr;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IClassFactory))
        {
            *ppv = static_cast<IClassFactory*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }

    IFACEMETHODIMP_(ULONG) AddRef() override
    {
        return static_cast<ULONG>(InterlockedIncrement(&m_cRef));
    }

    IFACEMETHODIMP_(ULONG) Release() override
    {
        LONG cRef = InterlockedDecrement(&m_cRef);
        if (cRef == 0)
        {
            delete this;
        }
        return static_cast<ULONG>(cRef);
    }

    IFACEMETHODIMP CreateInstance(_In_opt_ IUnknown* pUnkOuter, _In_ REFIID riid, _COM_Outptr_ void** ppv) override
    {
        if (ppv == nullptr)
        {
            return E_POINTER;
        }
        *ppv = nullptr;
        if (pUnkOuter)
        {
            return CLASS_E_NOAGGREGATION;
        }
        return CNoHelloProvider::CreateInstance(riid, ppv);
    }

    IFACEMETHODIMP LockServer(BOOL bLock) override
    {
        if (bLock)
        {
            DllAddRef();
        }
        else
        {
            DllRelease();
        }
        return S_OK;
    }

private:
    ~CClassFactory() { DllRelease(); }
    LONG m_cRef;
};
}  // namespace

STDAPI DllCanUnloadNow()
{
    return (g_cRef > 0) ? S_FALSE : S_OK;
}

STDAPI DllGetClassObject(_In_ REFCLSID rclsid, _In_ REFIID riid, _Outptr_ LPVOID FAR* ppv)
{
    if (ppv == nullptr)
    {
        return E_POINTER;
    }
    *ppv = nullptr;
    if (!IsEqualCLSID(rclsid, CLSID_NoHelloProvider))
    {
        return CLASS_E_CLASSNOTAVAILABLE;
    }
    CClassFactory* pcf = new (std::nothrow) CClassFactory();
    if (pcf == nullptr)
    {
        return E_OUTOFMEMORY;
    }
    HRESULT hr = pcf->QueryInterface(riid, ppv);
    pcf->Release();
    return hr;
}

BOOL WINAPI DllMain(HINSTANCE hinstDll, DWORD dwReason, LPVOID)
{
    if (dwReason == DLL_PROCESS_ATTACH)
    {
        g_hinst = hinstDll;
        // No DisableThreadLibraryCalls: this DLL links the static CRT (/MT), which needs thread notifications.
    }
    return TRUE;
}
