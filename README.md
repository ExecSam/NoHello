<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/assets/readme/logo-dark.svg">
    <img src="docs/assets/readme/logo.svg" width="220" alt="NoHello logo: a face inside a scanning frame">
  </picture>
</p>

<h1 align="center">NoHello</h1>

<p align="center">
  Face sign-in for Windows with the webcam you already have.<br>
  No IR camera, no cloud, no account. Your password is always still there.
</p>

<p align="center">
  <a href="#install">Install</a> ·
  <a href="#how-it-works">How it works</a> ·
  <a href="#security-model">Security</a> ·
  <a href="#uninstall">Uninstall</a> ·
  <a href="#recovery">Recovery</a> ·
  <a href="https://github.com/ExecSam/NoHello/issues">Issues</a>
</p>

<p align="center">
  <a href="https://github.com/ExecSam/NoHello/releases"><img src="https://img.shields.io/github/v/release/ExecSam/NoHello?label=release&color=4f46e5" alt="Latest release"></a>
  <a href="https://github.com/ExecSam/NoHello/releases"><img src="https://img.shields.io/github/downloads/ExecSam/NoHello/total?color=4f46e5" alt="Downloads"></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-MIT-blue" alt="License MIT"></a>
  <a href="#requirements"><img src="https://img.shields.io/badge/Windows-10%20%7C%2011%20x64-0078D4" alt="Windows 10 and 11, x64"></a>
  <a href="#requirements"><img src="https://img.shields.io/badge/camera-any%20RGB%20webcam-14b8a6" alt="Camera: any RGB webcam"></a>
</p>

NoHello adds a **face sign-in tile** to the Windows lock screen and sign-in screen. Sit down, look at the camera, and it unlocks, using an ordinary RGB webcam: the one built into your laptop, or a cheap USB one. Everything runs locally; nothing leaves the machine.

It is a convenience tool for a machine you physically control. Read the [security model](#security-model) before installing.

## Why not real Windows Hello?

Windows Hello Face only accepts cameras with an **infrared sensor** and a certified driver. That is a deliberate design choice: IR imaging plus depth/liveness checks make it much harder to fool with a photo or a screen. Microsoft does not let ordinary RGB webcams enrol, and there is no supported way to plug a third-party face matcher into Hello itself.

So NoHello does not pretend to be Hello. It is a separate, third-party **credential provider** (the same plug-in mechanism Windows uses for the password and PIN tiles) that runs its own face recognition and, on a match, signs in with your stored password. The trade-off is weaker spoof resistance than IR Hello, in exchange for working on hardware you already own.

## Requirements

- Windows 10 or 11, x64
- A **local** account with a password (Microsoft accounts and domain accounts are not supported yet)
- Any webcam that Windows sees as a normal camera
- Administrator rights to install

## Install

1. Download the latest release zip from [Releases](https://github.com/ExecSam/NoHello/releases) and extract it, or clone the repo:

   ```powershell
   git clone https://github.com/ExecSam/NoHello.git
   cd NoHello
   ```

2. In an **elevated** PowerShell (Run as administrator):

   ```powershell
   Set-ExecutionPolicy -Scope Process Bypass
   .\setup\Install-NoHello.ps1
   ```

The installer:

- copies the credential provider and engine to `C:\Program Files\NoHello`
- creates `C:\ProgramData\NoHello`, locked to SYSTEM and Administrators only
- if your Python is a per-user install, downloads the official python.org runtime of the same version from nuget.org (hash- and signature-checked) into `C:\Program Files\NoHello\python` instead of using your user-writable copy
- builds a Python venv and installs the engine's dependencies (isolated from your user environment, `pip.ini` and pip cache)
- downloads the face models and checks their SHA-256 hashes
- asks for your Windows password, **verifies it against Windows** before storing it as an LSA secret
- registers the credential provider
- opens a camera preview to enrol your face (turn your head slowly; good, even lighting helps)
- runs a self-test

Lock the screen (<kbd>Win</kbd>+<kbd>L</kbd>) and pick the NoHello tile. It starts scanning on its own; if it does not recognise you, click **Retry face scan** or switch to your password or PIN under *Sign-in options*.

## How it works

```mermaid
flowchart LR
    A["LogonUI<br/>(lock / sign-in screen)"] -->|loads| B["NoHelloCP.dll<br/>credential provider"]
    B -->|"starts, hidden, in a job object<br/>verify --user Sam --timeout 10"| C["nohello_engine.py<br/>local face engine"]
    C -->|frames| D[(Webcam)]
    C -->|"exit code 0 = match<br/>+ one JSON result line"| B
    B -->|"LsaRetrievePrivateData<br/>L$NoHello_Password"| E[(LSA secret<br/>SYSTEM only)]
    B -->|"KERB_INTERACTIVE_UNLOCK_LOGON"| F["Windows logon<br/>(LSA / Negotiate)"]
```

1. **Credential provider** (`cp/`, C++). LogonUI loads it alongside the built-in password and PIN providers. It only handles sign-in and unlock, never hides other providers, and starts one face scan per screen.
2. **Face engine** (`engine/`, Python + ONNX + OpenCV). Runs headless as SYSTEM: detect, align, embed, compare against your enrolled embeddings, and run a liveness check. It needs several consecutive matching live frames, then reports `match`, `nomatch`, `timeout` or `nocamera` and releases the camera.
3. **Stored password**. On a match the provider reads your password from an LSA private secret and hands Windows a normal interactive logon, exactly as if you had typed it. One attempt per match, no retry loops.

Enrolled faces are stored as numeric embeddings (not photos) in `C:\ProgramData\NoHello\faces`. Logs live in `C:\ProgramData\NoHello\logs` and never contain secrets. The engine CLI and component contract are documented in [docs/CONTRACT.md](docs/CONTRACT.md).

## Security model

Be clear about what this is: **a convenience feature, not a security upgrade.**

- **RGB faces are easier to spoof than IR Windows Hello.** NoHello has a software liveness check, but a determined attacker with a good photo, video or mask of you has a much better chance against an ordinary webcam than against an IR depth camera. Treat a NoHello sign-in as roughly "someone who looks like me is sitting at my desk".
- **Your password is stored on the machine.** It is kept as an LSA private secret (`L$NoHello_Password`), which is encrypted at rest and readable only by SYSTEM. That also means **any administrator, or any malware running as admin or SYSTEM, can recover it.** If your password is reused anywhere else, that matters. Using a unique local password for this PC is strongly recommended.
- **Your password and PIN always remain available.** NoHello never filters or replaces the built-in providers, so you can always sign in the normal way.
- **Offline only.** No network calls at sign-in. Models are downloaded once during setup and checked against pinned SHA-256 hashes.
- **Data directory is locked down.** `C:\ProgramData\NoHello` is accessible to SYSTEM and Administrators only, so standard users cannot read your face data or swap the engine's models.

**Good fit:** a personal desktop or laptop in a place you trust, where the threat is mostly "someone walked past while it was unlocked" and the win is not typing a password fifty times a day.

**Not a good fit:** shared or work machines, devices that leave your control often, anything where a compromised local login would be serious, or anywhere a security policy requires certified biometrics. Use real Windows Hello (IR camera or fingerprint) or a strong password there.

If you find a security issue, see [SECURITY.md](SECURITY.md).

## Uninstall

In an elevated PowerShell, from the extracted release or repo folder:

```powershell
.\setup\Uninstall-NoHello.ps1
```

This unregisters the credential provider, deletes the LSA secret, and removes the registry settings, `C:\ProgramData\NoHello` (including enrolled faces) and `C:\Program Files\NoHello`. Sign out or reboot afterwards so LogonUI drops the provider.

## Recovery

NoHello never hides the password or PIN tiles, so the first thing to try is **Sign-in options** on the lock screen and sign in normally, then run the uninstaller.

If the sign-in screen itself is broken (for example it hangs or crashes before you can pick another option), remove the provider registration offline from the Windows Recovery Environment:

1. Hold <kbd>Shift</kbd> and click **Restart** on the sign-in screen's power menu (or power off during boot three times) to reach WinRE.
2. Choose **Troubleshoot → Advanced options → Command Prompt**. If BitLocker is on, you will need your recovery key.
3. Find the Windows drive. It is often not `C:` in WinRE:

   ```cmd
   dir D:\Windows
   ```

4. Load the offline SOFTWARE hive and delete the NoHello registration (replace `D:` with your Windows drive):

   ```cmd
   reg load HKLM\OFFSOFT D:\Windows\System32\config\SOFTWARE
   reg delete "HKLM\OFFSOFT\Microsoft\Windows\CurrentVersion\Authentication\Credential Providers\{6B1E4D8A-3C2F-4E7B-9A51-0D2C8F1E7A43}" /f
   reg add "HKLM\OFFSOFT\NoHello" /v Enabled /t REG_DWORD /d 0 /f
   reg unload HKLM\OFFSOFT
   ```

5. Optionally rename the DLL as a belt-and-braces step:

   ```cmd
   ren "D:\Program Files\NoHello\NoHelloCP.dll" NoHelloCP.dll.disabled
   ```

6. Close the prompt, choose **Continue**, sign in with your password, then run `Uninstall-NoHello.ps1` to clean up the rest.

## Building from source

- **Credential provider** (`cp/`): C++ with Visual Studio 2022 (MSVC, x64) and the Windows SDK. Output is `NoHelloCP.dll`. Build Release x64; credential providers must match the OS bitness.
- **Engine** (`engine/`): Python 3. Create a venv and `pip install -r engine/requirements.txt`. You can exercise it without touching the lock screen:

  ```powershell
  python engine\nohello_engine.py selftest --data-dir .\scratch
  python engine\nohello_engine.py enroll --user test --data-dir .\scratch
  python engine\nohello_engine.py verify --user test --timeout 10 --data-dir .\scratch
  ```

- **Setup** (`setup/`): PowerShell scripts, run elevated.

Testing a credential provider can lock you out of your own machine. Do it in a VM, or keep a second admin account and the [recovery steps](#recovery) handy.

## Contributing

Issues and pull requests are welcome. A few ground rules:

- Read [docs/CONTRACT.md](docs/CONTRACT.md) first. It defines the interfaces between the provider, the engine and setup; change it deliberately and say why.
- Nothing in the credential provider may throw across a COM boundary, block LogonUI indefinitely, or log a secret.
- Never commit models, enrolled faces (`*.npz`) or anything from `C:\ProgramData\NoHello`.
- Report security issues privately, as described in [SECURITY.md](SECURITY.md), not as public issues.

## License

[MIT](LICENSE) © 2026 Sam Jackaman
