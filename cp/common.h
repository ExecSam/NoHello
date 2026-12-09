// NoHello credential provider - shared includes, CLSID and field layout.
// Layout follows Microsoft's SampleV2CredentialProvider (common.h), written fresh for NoHello.
#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif

// windows.h and ntstatus.h both define some STATUS_* codes; standard dance to get NTSTATUS values.
#define WIN32_NO_STATUS
#include <windows.h>
#undef WIN32_NO_STATUS
#include <ntstatus.h>

#include <unknwn.h>
#include <shlguid.h>
#include <credentialprovider.h>
#define SECURITY_WIN32
#include <security.h>
#include <ntsecapi.h>
#include <sddl.h>
#include <new>
#include <strsafe.h>

// {6B1E4D8A-3C2F-4E7B-9A51-0D2C8F1E7A43} - see docs/CONTRACT.md
extern const CLSID CLSID_NoHelloProvider;

#ifndef NT_SUCCESS
#define NT_SUCCESS(Status) (((NTSTATUS)(Status)) >= 0)
#endif

// Field IDs: order must match s_rgCredProvFieldDescriptors / s_rgFieldStatePairs.
enum NOHELLO_FIELD_ID : DWORD
{
    NHFI_TILEIMAGE  = 0,
    NHFI_LARGE_TEXT = 1,
    NHFI_STATUS     = 2,
    NHFI_RETRY      = 3,
    NHFI_NUM_FIELDS = 4,
};

struct FIELD_STATE_PAIR
{
    CREDENTIAL_PROVIDER_FIELD_STATE             cpfs;
    CREDENTIAL_PROVIDER_FIELD_INTERACTIVE_STATE cpfis;
};

static const FIELD_STATE_PAIR s_rgFieldStatePairs[NHFI_NUM_FIELDS] =
{
    { CPFS_DISPLAY_IN_BOTH,          CPFIS_NONE },  // NHFI_TILEIMAGE
    { CPFS_DISPLAY_IN_BOTH,          CPFIS_NONE },  // NHFI_LARGE_TEXT
    { CPFS_DISPLAY_IN_BOTH,          CPFIS_NONE },  // NHFI_STATUS
    { CPFS_DISPLAY_IN_SELECTED_TILE, CPFIS_NONE },  // NHFI_RETRY
};

static const CREDENTIAL_PROVIDER_FIELD_DESCRIPTOR s_rgCredProvFieldDescriptors[NHFI_NUM_FIELDS] =
{
    { NHFI_TILEIMAGE,  CPFT_TILE_IMAGE,   const_cast<PWSTR>(L"Image"),           CPFG_CREDENTIAL_PROVIDER_LOGO  },
    { NHFI_LARGE_TEXT, CPFT_LARGE_TEXT,   const_cast<PWSTR>(L"NoHello"),         CPFG_CREDENTIAL_PROVIDER_LABEL },
    { NHFI_STATUS,     CPFT_SMALL_TEXT,   const_cast<PWSTR>(L"Status"),          GUID_NULL },
    { NHFI_RETRY,      CPFT_COMMAND_LINK, const_cast<PWSTR>(L"Retry face scan"), GUID_NULL },
};

// User-visible strings (\u escapes keep the source ASCII-safe).
#define NH_TEXT_TITLE        L"NoHello"
#define NH_TEXT_RETRY        L"Retry face scan"
#define NH_TEXT_SCANNING     L"Looking for you…"
#define NH_TEXT_MATCH        L"Face recognised — signing in…"
#define NH_TEXT_NOMATCH      L"Face not recognised — click Retry"
#define NH_TEXT_NOCAMERA     L"Camera unavailable"
#define NH_TEXT_NOTENROLLED  L"Face not enrolled — run NoHello setup"
#define NH_TEXT_ERROR        L"Face scan error — click Retry"
#define NH_TEXT_NOTSETUP     L"NoHello not set up"
#define NH_TEXT_LOGONFAILED  L"Sign-in failed — use your password or PIN"
#define NH_TEXT_IDLE         L"Click Retry to scan your face"

// Module reference counting (Dll.cpp).
void DllAddRef();
void DllRelease();
extern HINSTANCE g_hinst;

// Process-wide "a NoHello sign-in attempt was rejected" flag (Dll.cpp). Lives outside the
// credential object because LogonUI may re-create providers/credentials after a failed logon;
// while set, new credentials do not auto-scan (manual Retry still works). Cleared on success.
void NhSetLogonFailed(bool fFailed);
bool NhIsLogonFailed();
#define HINST_THISDLL g_hinst
