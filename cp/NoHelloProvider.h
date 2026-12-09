// NoHello credential provider (ICredentialProvider + ICredentialProviderSetUserArray).
#pragma once
#include "NoHelloCredential.h"

class CNoHelloProvider final : public ICredentialProvider, public ICredentialProviderSetUserArray
{
public:
    static HRESULT CreateInstance(_In_ REFIID riid, _COM_Outptr_ void** ppv);

    // IUnknown
    IFACEMETHODIMP_(ULONG) AddRef() override;
    IFACEMETHODIMP_(ULONG) Release() override;
    IFACEMETHODIMP QueryInterface(_In_ REFIID riid, _COM_Outptr_ void** ppv) override;

    // ICredentialProvider
    IFACEMETHODIMP SetUsageScenario(CREDENTIAL_PROVIDER_USAGE_SCENARIO cpus, DWORD dwFlags) override;
    IFACEMETHODIMP SetSerialization(_In_ const CREDENTIAL_PROVIDER_CREDENTIAL_SERIALIZATION* pcpcs) override;
    IFACEMETHODIMP Advise(_In_ ICredentialProviderEvents* pcpe, _In_ UINT_PTR upAdviseContext) override;
    IFACEMETHODIMP UnAdvise() override;
    IFACEMETHODIMP GetFieldDescriptorCount(_Out_ DWORD* pdwCount) override;
    IFACEMETHODIMP GetFieldDescriptorAt(DWORD dwIndex,
                                        _Outptr_result_nullonfailure_ CREDENTIAL_PROVIDER_FIELD_DESCRIPTOR** ppcpfd) override;
    IFACEMETHODIMP GetCredentialCount(_Out_ DWORD* pdwCount, _Out_ DWORD* pdwDefault,
                                      _Out_ BOOL* pbAutoLogonWithDefault) override;
    IFACEMETHODIMP GetCredentialAt(DWORD dwIndex, _Outptr_result_nullonfailure_ ICredentialProviderCredential** ppcpc) override;

    // ICredentialProviderSetUserArray
    IFACEMETHODIMP SetUserArray(_In_ ICredentialProviderUserArray* users) override;

private:
    CNoHelloProvider();
    ~CNoHelloProvider();
    CNoHelloProvider(const CNoHelloProvider&) = delete;
    CNoHelloProvider& operator=(const CNoHelloProvider&) = delete;

    void _ReleaseCredential();

    LONG                               m_cRef;
    CREDENTIAL_PROVIDER_USAGE_SCENARIO m_cpus;
    CNoHelloCredential*                m_pCredential;  // null when disabled / unusable
};
