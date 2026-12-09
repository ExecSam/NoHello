; NoHello installer (Inno Setup 6). Built by build\Build-Release.ps1, which passes:
;   /DAppVersion=<x.y.z>  /DPayloadDir=<dist\payload>  /DWizardDir=<build\cache\wizard>
; Layout and behaviour: docs\CONTRACT-v2.md "Installer". The Credential Providers key (which makes the tile appear)
; is NOT written here: NoHello.exe enables it through the backend once onboarding succeeds.

#ifndef AppVersion
  #define VerFile FileOpen(SourcePath + "..\VERSION")
  #define AppVersion Trim(FileRead(VerFile))
  #expr FileClose(VerFile)
#endif
#ifndef PayloadDir
  #define PayloadDir SourcePath + "..\dist\payload"
#endif
#ifndef WizardDir
  #define WizardDir SourcePath + "..\build\cache\wizard"
#endif
#define AppIcon SourcePath + "..\app\Assets\app.ico"
; "{{" escapes the brace: Inno would otherwise parse {6B1E...} as a constant.
#define ClsidEsc "{{6B1E4D8A-3C2F-4E7B-9A51-0D2C8F1E7A43}"
#define PS "{sys}\WindowsPowerShell\v1.0\powershell.exe"
; Single-quoted ISPP string so the doubled quotes ("" = literal quote inside an Inno "Parameters" value) survive.
#define Backend '-NoProfile -NonInteractive -ExecutionPolicy Bypass -File ""{app}\backend\NoHello.Backend.ps1""'

[Setup]
AppId={{D7A4C2E9-5B31-4F86-9E0A-3C6B8F21A754}
AppName=NoHello
AppVersion={#AppVersion}
AppVerName=NoHello {#AppVersion}
AppPublisher=Sam Jackaman
AppPublisherURL=https://github.com/ExecSam/NoHello
AppSupportURL=https://github.com/ExecSam/NoHello/issues
AppUpdatesURL=https://github.com/ExecSam/NoHello/releases
AppCopyright=Copyright (c) 2026 Sam Jackaman (MIT)
VersionInfoVersion={#AppVersion}
VersionInfoProductName=NoHello
VersionInfoDescription=NoHello Setup
; Fixed, admin-only location: the engine runs as SYSTEM from here, so it must not be user-writable.
DefaultDirName={autopf}\NoHello
DisableWelcomePage=no
DisableDirPage=yes
; /DIR= and a previous install's folder are refused in PrepareToInstall; never reuse a recorded folder.
UsePreviousAppDir=no
DisableProgramGroupPage=yes
DisableReadyPage=no
PrivilegesRequired=admin
; x64 Windows only: the x64 NoHelloCP.dll cannot be loaded by Arm64 LogonUI.
ArchitecturesAllowed=x64os
ArchitecturesInstallIn64BitMode=x64os
; Windows 10 1809+
MinVersion=10.0.17763
WizardStyle=modern dark
WizardSizePercent=110
WizardImageFile={#WizardDir}\wizard-100.bmp,{#WizardDir}\wizard-150.bmp,{#WizardDir}\wizard-200.bmp
WizardSmallImageFile={#WizardDir}\wizard-small-100.bmp,{#WizardDir}\wizard-small-150.bmp,{#WizardDir}\wizard-small-200.bmp
WizardImageStretch=no
WizardImageBackColor=$000000
#if FileExists(AppIcon)
SetupIconFile={#AppIcon}
#endif
LicenseFile={#SourcePath}..\LICENSE
OutputBaseFilename=NoHello-Setup-{#AppVersion}
Compression=lzma2/ultra64
SolidCompression=yes
; Compress in a separate process: the 32-bit compiler runs out of address space on the ~250 MB payload.
LZMAUseSeparateProcess=yes
UninstallDisplayName=NoHello
UninstallDisplayIcon={app}\NoHello.exe
CloseApplications=yes
RestartApplications=no
SetupLogging=yes
ChangesAssociations=no

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Messages]
WelcomeLabel2=This will install NoHello {#AppVersion} - face sign-in for Windows with the webcam you already have.%n%nEverything runs locally; nothing leaves this PC. Your password and PIN always stay available as a fallback.%n%nNote: an ordinary RGB webcam is easier to fool with a photo or video than infrared Windows Hello. NoHello is a convenience feature for a PC you physically control.%n%nAfter installing, a short setup guides you through choosing a camera and enrolling your face.
FinishedHeadingLabel=NoHello is installed
FinishedLabel=Next: set up face sign-in. You'll pick a camera, confirm your Windows password and enrol your face - it takes about a minute.
FinishedLabelNoIcons=Next: set up face sign-in. You'll pick a camera, confirm your Windows password and enrol your face - it takes about a minute.

[InstallDelete]
; v1 (setup\Install-NoHello.ps1) leftovers and stale v2 trees: replaced wholesale, never merged.
Type: filesandordirs; Name: "{app}\python"
Type: filesandordirs; Name: "{app}\engine"
Type: filesandordirs; Name: "{app}\models"
Type: filesandordirs; Name: "{app}\setup"
Type: filesandordirs; Name: "{app}\backend"

[Files]
Source: "{#PayloadDir}\*"; DestDir: "{app}"; Excludes: "\NoHelloCP.dll"; Flags: ignoreversion recursesubdirs createallsubdirs
; LogonUI may have the DLL loaded: replace / delete it at reboot if it is in use.
Source: "{#PayloadDir}\NoHelloCP.dll"; DestDir: "{app}"; Flags: ignoreversion restartreplace uninsrestartdelete

[Registry]
; COM registration only (LogonUI loads the CLSID); the Credential Providers list entry is the backend's job.
Root: HKLM; Subkey: "SOFTWARE\Classes\CLSID\{#ClsidEsc}"; ValueType: string; ValueName: ""; ValueData: "NoHello"; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\CLSID\{#ClsidEsc}\InprocServer32"; ValueType: string; ValueName: ""; ValueData: "{app}\NoHelloCP.dll"
Root: HKLM; Subkey: "SOFTWARE\Classes\CLSID\{#ClsidEsc}\InprocServer32"; ValueType: string; ValueName: "ThreadingModel"; ValueData: "Apartment"

[Icons]
Name: "{autoprograms}\NoHello"; Filename: "{app}\NoHello.exe"; Comment: "Face sign-in settings"

[Run]
Filename: "{#PS}"; Parameters: "{#Backend} -Action PostInstall -Version {#AppVersion}"; StatusMsg: "Checking camera access..."; Flags: runhidden waituntilterminated
Filename: "{app}\NoHello.exe"; Parameters: "--onboarding"; Description: "Set up face sign-in now"; Flags: postinstall nowait skipifsilent

[UninstallRun]
; First: CP registration, LSA secret, HKLM\SOFTWARE\NoHello, C:\ProgramData\NoHello.
Filename: "{#PS}"; Parameters: "{#Backend} -Action Uninstall"; Flags: runhidden waituntilterminated; RunOnceId: "NoHelloBackendUninstall"

[UninstallDelete]
Type: filesandordirs; Name: "{app}\python"
Type: filesandordirs; Name: "{app}\engine"
Type: filesandordirs; Name: "{app}\setup"

[Code]
function PrepareToInstall(var NeedsRestart: Boolean): String;
var
  Expected: String;
begin
  Result := '';
  // SYSTEM runs python\ and engine\ from {app} at the sign-in screen: it must be the admin-only Program Files folder.
  Expected := ExpandConstant('{commonpf64}\NoHello');
  if CompareText(RemoveBackslashUnlessRoot(ExpandConstant('{app}')), Expected) <> 0 then
    Result := 'NoHello must be installed to ' + Expected + ' (it runs as SYSTEM at the sign-in screen, so a custom folder is not supported).';
end;

procedure RunBackend(const Args, Status: String);
var
  ResultCode: Integer;
  Script: String;
begin
  Script := ExpandConstant('{app}\backend\NoHello.Backend.ps1');
  if not FileExists(Script) then
    exit;
  WizardForm.StatusLabel.Caption := Status;
  if not Exec(ExpandConstant('{sys}\WindowsPowerShell\v1.0\powershell.exe'),
              '-NoProfile -NonInteractive -ExecutionPolicy Bypass -File "' + Script + '" ' + Args,
              '', SW_HIDE, ewWaitUntilTerminated, ResultCode) then
    Log('backend ' + Args + ': could not start')
  else
    Log('backend ' + Args + ': exit ' + IntToStr(ResultCode));
end;

procedure CurStepChanged(CurStep: TSetupStep);
begin
  // Upgrade: take the tile off LogonUI before its DLL/engine are replaced; PostInstall restores it.
  if CurStep = ssInstall then
    RunBackend('-Action Disable -Upgrade', 'Pausing face sign-in during the upgrade...');
end;
