# NoHello v2 — installer + onboarding contract

Supersedes the *Install layout* and *Setup* sections of CONTRACT.md. The credential provider (CP) behaviour in CONTRACT.md is unchanged
except where noted. Goal: a normal Windows installer (`NoHello-Setup-<ver>.exe`) with a graphical onboarding wizard. No PowerShell
prompts, no internet needed at install time.

## Why v1 broke
`setup\Install-NoHello.ps1` iterated `engine\models.json` as a list (`$m.file`) but the file is `{ "models": { "<key>": {file,url,sha256,...} } }`.
Under StrictMode that threw. v2 removes install-time model download entirely (models are bundled at build time).

## Install layout (v2)
```
C:\Program Files\NoHello\                     (admin-write only; inherits Program Files ACL)
    NoHello.exe                    onboarding + settings app (WPF, .NET Framework 4.8, requireAdministrator manifest)
    NoHelloCP.dll                  credential provider
    python\                        official CPython 3.14.x (NuGet "python" package, SHA512 + Authenticode verified at BUILD time)
        python.exe, pythonw.exe    opencv-python + numpy installed directly into python\Lib\site-packages (no venv)
    engine\nohello_engine.py, models.json
    models\*.onnx                  bundled, SHA256-pinned (engine still re-verifies on load)
    backend\NoHello.Backend.ps1    non-interactive admin backend used by installer/uninstaller (see below)
    unins000.exe                   Inno Setup uninstaller
C:\ProgramData\NoHello\           SYSTEM + Administrators full control only, inheritance off
    faces\<user>.npz,  logs\cp.log, logs\engine.log, logs\app.log, logs\backend.log
HKLM\SOFTWARE\NoHello
    Username, Domain (REG_SZ), Sid (REG_SZ), PythonExe = ...\python\pythonw.exe, EnginePath, CameraIndex (DWORD),
    TimeoutSec (DWORD, default 10), Enabled (DWORD), Version (REG_SZ), OnboardingComplete (DWORD)
LSA secret L$NoHello_Password  (unchanged)
```
Engine is invoked as `"<PythonExe>" -I -B "<EnginePath>" <cmd> ...` (isolated mode, no user site, no PYTHON* env).
Engine model lookup: `--models-dir` arg, else `<dir of engine>\..\models` if it exists, else `<data-dir>\models`.
CP is only registered (the `Credential Providers\{CLSID}` key) once onboarding completes successfully; uninstall removes it FIRST.

## Engine streaming protocol (new; existing CLI commands stay working)
All stream commands write **JSON Lines** to stdout (UTF-8, one object per line, flushed). The app reads stdout line by line.
Writing `quit\n` (or closing) stdin stops a stream command promptly and releases the camera; exit code then 5 (cancelled).
Frames: `{"type":"frame","jpeg":"<base64 JPEG, ~640px wide, mirrored for display>","w":640,"h":480,"faces":[{"box":[x,y,w,h],"score":0.98}], ...extra}` at ≤15 fps.
- `cameras` → probes indices 0..5 (DSHOW+MSMF), one line `{"type":"cameras","cameras":[{"index":0,"w":1280,"h":720,"thumb":"<b64 jpeg 240px>"}]}`; exit 0.
- `preview --camera N` → frames until quit. Each frame also has `"hint"`: "ok" | "noface" | "multiple" | "tooclose" | "toofar" | "dark".
- `enroll --user U --camera N --stream` → starts immediately (no keypress). Frames include `"step":i,"steps":5,"prompt":"Look straight at the camera"|"Turn slightly left"|...,"progress":0..1,"hint":...`.
  Ends with `{"type":"done","result":"ok"|"cancelled"|"error","frames":n,"message":"..."}`; exit 0 on ok.
- `verify --user U --camera N --stream` → frames include `"score","live","matched"` (per-frame), ends with `{"type":"result",...same fields as v1 verify JSON...}`; exit codes as v1.
- Any fatal error → `{"type":"error","message":"..."}` then non-zero exit. Never print anything else to stdout (logs go to the log file).

## Backend (`backend\NoHello.Backend.ps1`, run elevated by installer/app with `-Action <X>`; non-interactive; JSON result on last stdout line; exit 0/1)
- `PostInstall` — create/repair ProgramData ACLs, write static registry values (PythonExe, EnginePath, Version), run `selftest` (as SYSTEM via temporary scheduled task, output to a file in ProgramData) and report.
- `Enable` / `Disable` — add/remove the Credential Providers registration (HKCR CLSID InprocServer32 is written by installer always; the CP list key is what enables the tile). `Enabled` reg value mirrors it.
- `Uninstall` — remove CP registration first, delete LSA secret, delete HKLM\SOFTWARE\NoHello, delete ProgramData\NoHello (faces + logs), delete scheduled task if left over. Idempotent, never throws on missing items.
- `SystemSelfTest` — run engine `selftest` as SYSTEM and return its JSON.
The app does password storage (LSA) and enrollment itself (it is already elevated); it calls the backend for Enable/Disable/SystemSelfTest.

## Onboarding app (NoHello.exe)
- First run (`OnboardingComplete` != 1) or `--onboarding`: wizard. Otherwise opens Settings.
- Wizard pages: Welcome (what it is, honest RGB-spoofing note, password/PIN stays as fallback) → Camera (thumbnails from `cameras`, live `preview`, pick one) →
  Account (current interactive user shown, PasswordBox, validated with LogonUser, stored via LsaStorePrivateData; buffers zeroed; never logged) →
  Face enrolment (live preview, pose prompt, progress ring, hints) → Test (live `verify --stream`, shows match + scores; retry/re-enrol) →
  Finish (enables CP via backend, sets OnboardingComplete=1, "Press Win+L to try it").
- Settings: status (enabled, user, camera, enrolled date, last scan results from logs), toggle Enabled, Re-enrol face, Test, Update password, Change camera, Timeout slider, open logs folder, Uninstall (launches unins000.exe).
- Look: dark, polished, matches docs\assets\readme\logo.png (black background, neon purple #A33CFF → cyan #22B8FF gradient accents, Segoe UI Variable), rounded cards, smooth transitions. Window icon from app.ico.
- Errors are shown in-app in plain language; full details go to logs\app.log.

## Build (`build\Build-Release.ps1`, unelevated)
1. build CP (cp\build.cmd ship) 2. build app (dotnet build -c Release, net48) 3. stage `dist\payload`: download NuGet python (pinned version, SHA512 verified from nuget catalog, Authenticode-check python.exe), pip install `-r engine\requirements.txt` into it with `--only-binary :all:`, copy engine + models (fetch + SHA256 verify into a build cache), backend, app, DLL
4. ISCC `installer\NoHello.iss` → `dist\NoHello-Setup-<ver>.exe`.
Version from a single `VERSION` file at repo root (0.2.0).

## Installer (Inno Setup 6, `installer\NoHello.iss`)
- PrivilegesRequired=admin, x64os only, Windows 10 1809+; modern wizard style with logo; MIT license page; AppId fixed GUID.
- Files → `{autopf}\NoHello`; writes HKCR CLSID\{CLSID}\InprocServer32 (Apartment) — NOT the Credential Providers key.
- On upgrade: backend `Disable` before files are replaced (DLL may be loaded by LogonUI → use `restartreplace` + `uninsrestartdelete` flags).
- [Run]: backend PostInstall (hidden, status text "Checking camera access…"), then `NoHello.exe --onboarding` (postinstall, checked, "Set up face sign-in now").
- [UninstallRun]: backend `-Action Uninstall` first. Start menu shortcut "NoHello". Add/Remove Programs entry with icon.
- Old v1 cleanup: if C:\ProgramData\NoHello\venv exists, remove it in PostInstall.
