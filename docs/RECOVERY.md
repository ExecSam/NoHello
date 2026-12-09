# NoHello recovery: removing the credential provider when sign-in is broken

NoHello never filters the other providers, so the password and PIN tiles should
always stay available ("Sign-in options" on the lock screen). Use the steps below
only if LogonUI itself misbehaves, for example if it crashes, loops or shows a
black screen.

CLSID: `{6B1E4D8A-3C2F-4E7B-9A51-0D2C8F1E7A43}`

## Option A: you can still sign in (password/PIN tile works)
Open NoHello from the Start menu and switch face sign-in off, or uninstall it from
Settings > Apps > Installed apps > NoHello. To take the tile off the sign-in screen
from an elevated command prompt without uninstalling:
```
reg delete "HKLM\SOFTWARE\Microsoft\Windows\CurrentVersion\Authentication\Credential Providers\{6B1E4D8A-3C2F-4E7B-9A51-0D2C8F1E7A43}" /f
reg add HKLM\SOFTWARE\NoHello /v Enabled /t REG_DWORD /d 0 /f
```

## Option B: Safe Mode
Registered third-party credential providers are still loaded in Safe Mode, so
Safe Mode is not a reliable way out. If it does let you sign in, run Option A.

## Option C: offline, from WinRE (always works)
1. Get to WinRE: hold Shift and click Restart on the sign-in screen, or power off
   during boot twice. Then go to Troubleshoot > Advanced options > Command Prompt.
2. Find the Windows volume. WinRE often assigns it a letter other than C:.
   ```
   dir C:\Windows\System32\config\SOFTWARE
   dir D:\Windows\System32\config\SOFTWARE
   ```
   If the volume is BitLocker-encrypted, unlock it first:
   `manage-bde -unlock C: -RecoveryPassword <48-digit key>`
   (the key is at https://account.microsoft.com/devices/recoverykey or wherever you saved it).
3. Load the offline SOFTWARE hive under a temporary name. Do not use
   `HKLM\SOFTWARE`, because that is WinRE's own hive. Replace `C:` with the
   letter you found:
   ```
   reg load HKLM\OFFSOFT C:\Windows\System32\config\SOFTWARE
   ```
4. Delete the provider registration and disable NoHello:
   ```
   reg delete "HKLM\OFFSOFT\Microsoft\Windows\CurrentVersion\Authentication\Credential Providers\{6B1E4D8A-3C2F-4E7B-9A51-0D2C8F1E7A43}" /f
   reg delete "HKLM\OFFSOFT\Classes\CLSID\{6B1E4D8A-3C2F-4E7B-9A51-0D2C8F1E7A43}" /f
   reg add "HKLM\OFFSOFT\NoHello" /v Enabled /t REG_DWORD /d 0 /f
   ```
5. Unload the hive. Close any `regedit` that has it open first, or the unload fails:
   ```
   reg unload HKLM\OFFSOFT
   ```
6. Close the prompt, choose Continue, and Windows boots with the stock providers only.

Quicker alternative to steps 3–5: rename the DLL so that LogonUI cannot load it
and skips the provider:
```
ren "C:\Program Files\NoHello\NoHelloCP.dll" NoHelloCP.dll.disabled
```

Once you are back in Windows, uninstall NoHello from Settings > Apps > Installed apps
to clean up the rest: the LSA secret, the ProgramData folder and the registry keys.
