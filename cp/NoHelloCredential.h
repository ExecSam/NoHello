// NoHello credential (one tile). Owns the face-scan worker thread.
#pragma once
#include "helpers.h"

class CNoHelloCredential final : public ICredentialProviderCredential2
{
public:
    static HRESULT CreateInstance(CREDENTIAL_PROVIDER_USAGE_SCENARIO cpus, const NoHelloConfig& cfg,
                                  bool fSetUp, PCWSTR pszUserSid, _Outptr_ CNoHelloCredential** ppcred);

    // IUnknown
    IFACEMETHODIMP_(ULONG) AddRef() override;
    IFACEMETHODIMP_(ULONG) Release() override;
    IFACEMETHODIMP QueryInterface(_In_ REFIID riid, _COM_Outptr_ void** ppv) override;

    // ICredentialProviderCredential
    IFACEMETHODIMP Advise(_In_ ICredentialProviderCredentialEvents* pcpce) override;
    IFACEMETHODIMP UnAdvise() override;
    IFACEMETHODIMP SetSelected(_Out_ BOOL* pbAutoLogon) override;
    IFACEMETHODIMP SetDeselected() override;
    IFACEMETHODIMP GetFieldState(DWORD dwFieldID, _Out_ CREDENTIAL_PROVIDER_FIELD_STATE* pcpfs,
                                 _Out_ CREDENTIAL_PROVIDER_FIELD_INTERACTIVE_STATE* pcpfis) override;
    IFACEMETHODIMP GetStringValue(DWORD dwFieldID, _Outptr_result_nullonfailure_ PWSTR* ppsz) override;
    IFACEMETHODIMP GetBitmapValue(DWORD dwFieldID, _Outptr_result_nullonfailure_ HBITMAP* phbmp) override;
    IFACEMETHODIMP GetCheckboxValue(DWORD dwFieldID, _Out_ BOOL* pbChecked,
                                    _Outptr_result_nullonfailure_ PWSTR* ppszLabel) override;
    IFACEMETHODIMP GetComboBoxValueCount(DWORD dwFieldID, _Out_ DWORD* pcItems,
                                         _Deref_out_range_(<, *pcItems) _Out_ DWORD* pdwSelectedItem) override;
    IFACEMETHODIMP GetComboBoxValueAt(DWORD dwFieldID, DWORD dwItem,
                                      _Outptr_result_nullonfailure_ PWSTR* ppszItem) override;
    IFACEMETHODIMP GetSubmitButtonValue(DWORD dwFieldID, _Out_ DWORD* pdwAdjacentTo) override;
    IFACEMETHODIMP SetStringValue(DWORD dwFieldID, _In_ PCWSTR psz) override;
    IFACEMETHODIMP SetCheckboxValue(DWORD dwFieldID, BOOL bChecked) override;
    IFACEMETHODIMP SetComboBoxSelectedValue(DWORD dwFieldID, DWORD dwSelectedItem) override;
    IFACEMETHODIMP CommandLinkClicked(DWORD dwFieldID) override;
    IFACEMETHODIMP GetSerialization(_Out_ CREDENTIAL_PROVIDER_GET_SERIALIZATION_RESPONSE* pcpgsr,
                                    _Out_ CREDENTIAL_PROVIDER_CREDENTIAL_SERIALIZATION* pcpcs,
                                    _Outptr_result_maybenull_ PWSTR* ppszOptionalStatusText,
                                    _Out_ CREDENTIAL_PROVIDER_STATUS_ICON* pcpsiOptionalStatusIcon) override;
    IFACEMETHODIMP ReportResult(NTSTATUS ntsStatus, NTSTATUS ntsSubstatus,
                                _Outptr_result_maybenull_ PWSTR* ppszOptionalStatusText,
                                _Out_ CREDENTIAL_PROVIDER_STATUS_ICON* pcpsiOptionalStatusIcon) override;

    // ICredentialProviderCredential2
    IFACEMETHODIMP GetUserSid(_Outptr_result_nullonfailure_ PWSTR* ppszSid) override;

    // Called by the provider (LogonUI thread).
    void    SetProviderEvents(ICredentialProviderEvents* pcpe, UINT_PTR upAdviseContext);
    HRESULT StartScan();      // S_FALSE if a scan is already running
    void    StopScan();       // signals the worker, kills the engine, joins with a timeout
    bool    IsReady();        // matched and not yet consumed / expired
    bool    IsAutoScanDone();

private:
    CNoHelloCredential();
    ~CNoHelloCredential();
    CNoHelloCredential(const CNoHelloCredential&) = delete;
    CNoHelloCredential& operator=(const CNoHelloCredential&) = delete;

    HRESULT _Initialize(CREDENTIAL_PROVIDER_USAGE_SCENARIO cpus, const NoHelloConfig& cfg, bool fSetUp,
                        PCWSTR pszUserSid);
    static DWORD WINAPI s_ScanThreadProc(LPVOID pv);
    void _ScanThread();
    void _SetStatus(PCWSTR pszStatus);
    bool _IsReadyLocked() const;

    LONG                                 m_cRef;
    CRITICAL_SECTION                     m_cs;           // guards everything below
    CREDENTIAL_PROVIDER_USAGE_SCENARIO   m_cpus;
    NoHelloConfig                        m_cfg;          // immutable after _Initialize
    bool                                 m_fSetUp;
    WCHAR                                m_szSid[192];
    WCHAR                                m_szStatus[128];
    ICredentialProviderCredentialEvents* m_pCredEvents;
    ICredentialProviderEvents*           m_pProvEvents;
    UINT_PTR                             m_upAdviseContext;
    HANDLE                               m_hStop;        // manual-reset; immutable after _Initialize
    HANDLE                               m_hThread;
    bool                                 m_fScanning;
    bool                                 m_fReady;
    ULONGLONG                            m_tReady;
    bool                                 m_fAutoScanDone;
};
