# NoHello — component contract

NoHello = face sign-in for Windows using an ordinary RGB webcam (no IR, so real Windows Hello Face is impossible).
It is a third-party **credential provider** (lock screen + sign-in tile) backed by a local face-recognition engine.
Everything is offline. Public, open-source (MIT). GitHub: ExecSam/NoHello.

## Install layout (machine-wide)
```
C:\Program Files\NoHello\
    NoHelloCP.dll                 credential provider (x64, C++)
    engine\nohello_engine.py      face engine (Python)
    engine\requirements.txt
C:\ProgramData\NoHello\           ACL: SYSTEM + Administrators full control ONLY (no Users read)
    venv\                         Python venv (python.exe / pythonw.exe in venv\Scripts)
    models\                       ONNX models, SHA256-pinned
    faces\<username>.npz          enrolled embeddings
    logs\cp.log, logs\engine.log  rolling, <1 MB each, never log secrets
HKLM\SOFTWARE\NoHello
    Username   REG_SZ   local account name (e.g. "Sam")
    Domain     REG_SZ   computer name for local accounts (".") 
    PythonExe  REG_SZ   full path to venv pythonw.exe
    EnginePath REG_SZ   full path to nohello_engine.py
    TimeoutSec REG_DWORD default 10
    Enabled    REG_DWORD 1
LSA private data key:  L$NoHello_Password   (the account password, UTF-16, written via LsaStorePrivateData; readable only by SYSTEM)
```

## Engine CLI (`nohello_engine.py`)
Runs under the venv python. Must work headless as SYSTEM inside LogonUI's session.
- `enroll --user <name> [--frames 30] [--data-dir DIR]` — interactive, shows OpenCV preview window, captures face embeddings across varied poses, writes `faces\<name>.npz`.
- `verify --user <name> [--timeout 10] [--data-dir DIR]` — headless. Opens camera, loops: detect → align → embed → compare against enrolled → liveness/anti-spoof. Success needs K consecutive-ish matching live frames.
  Writes exactly one JSON line to stdout at the end: `{"result":"match"|"nomatch"|"timeout"|"nocamera"|"error","score":float,"live":float,"ms":int}`
  Exit codes: **0 = match**, 1 = nomatch/timeout, 2 = no camera, 3 = not enrolled, 4 = other error.
- `selftest` — loads models, opens camera, grabs a frame, reports JSON; exit 0 if OK.
- `--data-dir` defaults to `C:\ProgramData\NoHello`.
Camera: OpenCV `CAP_MSMF` first then `CAP_DSHOW`; device index from `HKLM\SOFTWARE\NoHello\CameraIndex` (default 0). Release camera promptly.

## Credential provider behaviour
- CLSID: `{6B1E4D8A-3C2F-4E7B-9A51-0D2C8F1E7A43}`; registered under
  `HKLM\SOFTWARE\Microsoft\Windows\CurrentVersion\Authentication\Credential Providers\{CLSID}` and `HKCR\CLSID\{CLSID}\InprocServer32` (ThreadingModel Apartment).
- Supports `CPUS_LOGON` and `CPUS_UNLOCK_WORKSTATION` only (E_NOTIMPL otherwise). Never filters other providers — password/PIN always remain as fallback.
- One tile: logo/image, large text "NoHello", status text ("Looking for you…", "Face not recognised — click Retry", "Camera unavailable").
  Fields: tile image, large text, small status text, command link "Retry face scan".
- On `SetUsageScenario`/`Advise`: starts a worker thread that launches the engine (`CreateProcessW`, `CREATE_NO_WINDOW`, assigned to a job object with KILL_ON_JOB_CLOSE) with `verify --user <Username> --timeout <TimeoutSec>`. Waits with a hard ceiling (timeout+5 s), then kills.
- On exit code 0: mark credential ready and call `ICredentialProviderEvents::CredentialsChanged(adviseContext)`; `GetCredentialCount` then returns `pdwDefault=0, pbAutoLogonWithDefault=TRUE` → LogonUI calls `GetSerialization`.
- `GetSerialization`: read password via `LsaOpenPolicy`/`LsaRetrievePrivateData(L"L$NoHello_Password")`, build `KERB_INTERACTIVE_UNLOCK_LOGON` (KerbInteractiveLogon for CPUS_LOGON, KerbWorkstationUnlockLogon for unlock), pack with the standard KerbInteractiveUnlockLogonPack pattern, authentication package via `LsaLookupAuthenticationPackage(NEGOSSP_NAME_A)`. SecureZero all password buffers. After one auto-logon attempt, reset ready flag (no loops). If `ReportResult` indicates failure, show status and do not auto-retry.
- Auto-scan runs once per scenario; Retry link re-runs it. Disabled if `Enabled`=0 or registry/secret missing (tile shows "NoHello not set up").
- Absolutely no exceptions escaping COM boundaries, no crashes in LogonUI: catch everything, check every HRESULT, thread-safe state (critical section), clean shutdown in `UnAdvise`/destructor (signal + kill job + join thread with timeout).
- Log to `C:\ProgramData\NoHello\logs\cp.log` (timestamped, no secrets).
- Also implements `ICredentialProviderCredential2::GetUserSid` returning the configured user's SID so the tile associates with that user on Win10/11 (provider implements `ICredentialProviderSetUserArray`).

## Setup
`setup\Install-NoHello.ps1` (admin): copies files, creates ProgramData + ACLs, venv + pip install, downloads/verifies models, prompts for password (validates with LogonUser before storing to LSA), writes registry, registers CP, runs enrollment, runs selftest.
`setup\Uninstall-NoHello.ps1` (admin): unregisters CP, deletes LSA secret, removes registry + ProgramData + Program Files dir.
Recovery note in README: if the lock screen misbehaves, boot Safe Mode (third-party CPs still load in safe mode?) — document `reg delete` of the Credential Providers key from WinRE.
