// NoHello credential provider - helpers (config, LSA secret, KERB packing, engine runner, logging).
#pragma once
#include "common.h"

// ---- logging (never pass secrets) -------------------------------------------------------------
void NhLog(_Printf_format_string_ PCWSTR pszFormat, ...);
void NhSetLogDirectory(PCWSTR pszDir);

// ---- configuration ----------------------------------------------------------------------------
enum class NhConfigState
{
    Ok,         // everything present and valid
    Disabled,   // Enabled = 0
    NotSetUp,   // registry values missing / invalid
};

struct NoHelloConfig
{
    WCHAR username[257];      // UNLEN + 1
    WCHAR domain[256];        // resolved: "." / "" -> computer name
    WCHAR pythonExe[MAX_PATH];
    WCHAR enginePath[MAX_PATH];
    WCHAR dataDir[MAX_PATH];  // optional --data-dir for the engine (test mode only; empty in production)
    DWORD timeoutSec;
    DWORD enabled;
};

// Reads HKLM\SOFTWARE\NoHello (or, only in NOHELLO_TESTHOST builds, the ini named by
// %NOHELLO_TEST_CONFIG%). Never throws. *pcfg is always initialised.
NhConfigState LoadConfig(_Out_ NoHelloConfig* pcfg);

// Reads the account password (LSA private data L$NoHello_Password; test builds: ini Password=).
// Caller must SecureZeroMemory the buffer.
HRESULT RetrievePassword(_Out_writes_(cchBuf) PWSTR pszBuf, DWORD cchBuf);

// String SID of domain\username. CoTaskMem-allocated (*ppszSid) on success.
HRESULT LookupUserSid(PCWSTR pszDomain, PCWSTR pszUser, _Outptr_ PWSTR* ppszSid);

// ---- COM / field helpers ----------------------------------------------------------------------
HRESULT CoTaskStrDup(PCWSTR psz, _Outptr_ PWSTR* ppsz);
HRESULT FieldDescriptorCoAllocCopy(const CREDENTIAL_PROVIDER_FIELD_DESCRIPTOR& rcpfd,
                                   _Outptr_ CREDENTIAL_PROVIDER_FIELD_DESCRIPTOR** ppcpfd);

// ---- serialization ----------------------------------------------------------------------------
// Builds a packed KERB_INTERACTIVE_UNLOCK_LOGON (offsets instead of pointers) in a CoTaskMem buffer.
HRESULT BuildKerbInteractiveUnlockLogon(CREDENTIAL_PROVIDER_USAGE_SCENARIO cpus,
                                        PCWSTR pszDomain, PCWSTR pszUser, PCWSTR pszPassword,
                                        _Outptr_result_bytebuffer_(*pcb) BYTE** prgb, _Out_ DWORD* pcb);
HRESULT RetrieveNegotiateAuthPackage(_Out_ ULONG* pulAuthPackage);

// ---- engine -----------------------------------------------------------------------------------
enum class EngineResult
{
    Match,
    NoMatch,
    NoCamera,
    NotEnrolled,
    Timeout,     // hard ceiling hit, engine killed
    Error,
    Cancelled,   // hStop signalled, engine killed
};

// Runs `python engine verify --user <u> --timeout <t>` in a kill-on-close job, waits up to
// timeout+5 s or until hStop is signalled. Never throws.
EngineResult RunEngine(const NoHelloConfig& cfg, HANDLE hStop);
PCWSTR EngineResultName(EngineResult r);
