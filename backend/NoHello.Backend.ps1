#Requires -Version 5.1
<#
.SYNOPSIS
    NoHello admin backend (docs\CONTRACT-v2.md "Backend"). Non-interactive; run elevated by the installer,
    the uninstaller and NoHello.exe.

.DESCRIPTION
    powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass -File NoHello.Backend.ps1 -Action <X>

      PostInstall     create/repair C:\ProgramData\NoHello (SYSTEM + Administrators only), remove v1 leftovers
                      (ProgramData venv/tmp/models, Program Files setup\), write static registry values, run the
                      engine selftest as SYSTEM and report it. Re-enables the CP after an upgrade if it was on.
      Enable          register the credential provider (Credential Providers\{CLSID}); Enabled=1
      Disable         unregister it; Enabled=0. With -Upgrade (installer, before replacing files) remembers
                      that it was enabled so PostInstall turns it back on.
      Uninstall       CP registration first, then LSA secret, HKLM\SOFTWARE\NoHello, ProgramData\NoHello,
                      leftover scheduled task, v1 leftovers. Idempotent; never fails on missing items.
      SystemSelfTest  run `engine selftest` as SYSTEM (temporary scheduled task) and return its JSON.

    Output: human-readable progress lines, then ONE JSON object on the last stdout line:
      {"action":"...","ok":true|false,"message":"...", ...action-specific fields}
    Exit code 0 = ok, 1 = failed. Log: C:\ProgramData\NoHello\logs\backend.log (never contains secrets).
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)]
    [ValidateSet('PostInstall', 'Enable', 'Disable', 'Uninstall', 'SystemSelfTest')]
    [string]$Action,
    # Install root (contains NoHelloCP.dll, python\, engine\). Default: parent of this script's folder.
    [string]$InstallDir,
    # Written to HKLM\SOFTWARE\NoHello\Version by PostInstall. Default: VERSION file in InstallDir, if any.
    [string]$Version,
    # Disable only: remember the enabled state so PostInstall restores it (used by the installer on upgrade).
    [switch]$Upgrade,
    [ValidateRange(10, 600)][int]$SelfTestTimeoutSec = 90
)

Set-StrictMode -Version 2.0
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'

# ------------------------------------------------------------------------------------------- constants
$Clsid        = '{6B1E4D8A-3C2F-4E7B-9A51-0D2C8F1E7A43}'
$DataDir      = Join-Path $env:ProgramData 'NoHello'
$LogDir       = Join-Path $DataDir 'logs'
$RegKey       = 'HKLM:\SOFTWARE\NoHello'
$CpRegKey     = "HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Authentication\Credential Providers\$Clsid"
$ClsidKey     = "HKLM:\SOFTWARE\Classes\CLSID\$Clsid"
$SelfTestTask = 'NoHello-SystemSelfTest'
$SidSystem    = 'S-1-5-18'
$SidAdmins    = 'S-1-5-32-544'

# ($PSScriptRoot is empty inside param() defaults under powershell.exe -File, so resolve it here.)
if (-not $InstallDir) { $InstallDir = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path) }
$InstallDir = [IO.Path]::GetFullPath($InstallDir).TrimEnd('\')
$PythonExe  = Join-Path $InstallDir 'python\python.exe'     # console build: used for captured output (selftest)
$PythonwExe = Join-Path $InstallDir 'python\pythonw.exe'    # windowless build: what the CP runs
$EnginePath = Join-Path $InstallDir 'engine\nohello_engine.py'
$DllPath    = Join-Path $InstallDir 'NoHelloCP.dll'

# ------------------------------------------------------------------------------------------- logging
$script:LogBuffer = New-Object System.Collections.Generic.List[string]
function Write-Log([string]$Message, [string]$Level = 'INFO') {
    $line = '{0} {1,-5} [{2}] {3}' -f (Get-Date -Format 'yyyy-MM-dd HH:mm:ss'), $Level, $Action, $Message
    $script:LogBuffer.Add($line)
    Write-Host $Message
    # Logging must never throw (e.g. the locked data dir is unreadable when not elevated).
    try {
        if (Test-Path -LiteralPath $LogDir -PathType Container) {
            Add-Content -LiteralPath (Join-Path $LogDir 'backend.log') -Value $line -Encoding UTF8
        }
    } catch { }
}

function Complete-Backend([bool]$Ok, [string]$Message, [hashtable]$Extra = @{}) {
    $o = [ordered]@{ action = $Action; ok = $Ok; message = $Message }
    foreach ($k in $Extra.Keys) { $o[$k] = $Extra[$k] }
    Write-Log ("result ok={0}: {1}" -f $Ok, $Message) $(if ($Ok) { 'INFO' } else { 'ERROR' })
    # Last stdout line = the JSON result (the app/installer parse this).
    [Console]::Out.WriteLine(($o | ConvertTo-Json -Compress -Depth 6))
    if ($Ok) { exit 0 } else { exit 1 }
}

# ------------------------------------------------------------------------------------------- native helpers
if (-not ('NoHelloBackend.Native' -as [type])) {
    Add-Type -TypeDefinition @'
using System;
using System.ComponentModel;
using System.Runtime.InteropServices;
namespace NoHelloBackend {
    public static class Native {
        [StructLayout(LayoutKind.Sequential)] struct LSA_UNICODE_STRING { public ushort Length, MaximumLength; public IntPtr Buffer; }
        [StructLayout(LayoutKind.Sequential)] struct LSA_OBJECT_ATTRIBUTES { public int Length; public IntPtr RootDirectory, ObjectName; public uint Attributes; public IntPtr SecurityDescriptor, SecurityQualityOfService; }
        [DllImport("advapi32.dll")] static extern uint LsaOpenPolicy(IntPtr s, ref LSA_OBJECT_ATTRIBUTES oa, uint access, out IntPtr h);
        [DllImport("advapi32.dll")] static extern uint LsaStorePrivateData(IntPtr h, ref LSA_UNICODE_STRING key, IntPtr data);
        [DllImport("advapi32.dll")] static extern uint LsaRetrievePrivateData(IntPtr h, ref LSA_UNICODE_STRING key, out IntPtr data);
        [DllImport("advapi32.dll")] static extern uint LsaFreeMemory(IntPtr p);
        [DllImport("advapi32.dll")] static extern uint LsaClose(IntPtr h);
        [DllImport("advapi32.dll")] static extern int LsaNtStatusToWinError(uint s);
        [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)] static extern bool MoveFileExW(string a, string b, int f);
        const uint POLICY_GET_PRIVATE_INFORMATION = 0x4, POLICY_CREATE_SECRET = 0x20, NOT_FOUND = 0xC0000034;

        static IntPtr Open(uint access) {
            LSA_OBJECT_ATTRIBUTES oa = new LSA_OBJECT_ATTRIBUTES(); oa.Length = Marshal.SizeOf(typeof(LSA_OBJECT_ATTRIBUTES));
            IntPtr h; uint st = LsaOpenPolicy(IntPtr.Zero, ref oa, access, out h);
            if (st != 0) throw new Win32Exception(LsaNtStatusToWinError(st), "LsaOpenPolicy failed");
            return h;
        }
        static LSA_UNICODE_STRING Key(string name, out IntPtr mem) {
            mem = Marshal.StringToHGlobalUni(name);
            LSA_UNICODE_STRING k = new LSA_UNICODE_STRING(); k.Buffer = mem; k.Length = k.MaximumLength = (ushort)(name.Length * 2);
            return k;
        }
        /// Deletes an LSA private-data secret; a missing secret is not an error.
        public static void DeleteSecret(string name) {
            IntPtr h = Open(POLICY_CREATE_SECRET), mem;
            try {
                LSA_UNICODE_STRING k = Key(name, out mem);
                try {
                    uint st = LsaStorePrivateData(h, ref k, IntPtr.Zero);
                    if (st != 0 && st != NOT_FOUND) throw new Win32Exception(LsaNtStatusToWinError(st), "LsaStorePrivateData(delete) failed");
                } finally { Marshal.FreeHGlobal(mem); }
            } finally { LsaClose(h); }
        }
        /// True if the secret exists. Its bytes are zeroed before being freed and never returned.
        public static bool SecretExists(string name) {
            IntPtr h = Open(POLICY_GET_PRIVATE_INFORMATION), mem, data = IntPtr.Zero;
            try {
                LSA_UNICODE_STRING k = Key(name, out mem);
                try {
                    uint st = LsaRetrievePrivateData(h, ref k, out data);
                    if (st == NOT_FOUND) return false;
                    if (st != 0) throw new Win32Exception(LsaNtStatusToWinError(st), "LsaRetrievePrivateData failed");
                    if (data == IntPtr.Zero) return false;
                    LSA_UNICODE_STRING s = (LSA_UNICODE_STRING)Marshal.PtrToStructure(data, typeof(LSA_UNICODE_STRING));
                    if (s.Buffer != IntPtr.Zero) for (int i = 0; i < s.MaximumLength; i++) Marshal.WriteByte(s.Buffer, i, 0);
                    return s.Length > 0;
                } finally { if (data != IntPtr.Zero) LsaFreeMemory(data); Marshal.FreeHGlobal(mem); }
            } finally { LsaClose(h); }
        }
        public static void DeleteOnReboot(string path) {
            if (!MoveFileExW(path, null, 4)) throw new Win32Exception(Marshal.GetLastWin32Error(), "MoveFileEx(DELAY_UNTIL_REBOOT) failed for " + path);
        }
    }
}
'@
}

# ------------------------------------------------------------------------------------------- helpers
function Get-RegValue([string]$Name, $Default = $null) {
    $p = Get-ItemProperty -LiteralPath $RegKey -ErrorAction SilentlyContinue
    if ($p -and ($p.PSObject.Properties.Name -contains $Name)) { return $p.$Name }
    $Default
}

function Set-RegValue([string]$Path, [string]$Name, $Value, [string]$Type) {
    if (-not (Test-Path -LiteralPath $Path)) { New-Item -Path $Path -Force | Out-Null }
    New-ItemProperty -LiteralPath $Path -Name $Name -Value $Value -PropertyType $Type -Force | Out-Null
}

function Remove-RegValue([string]$Path, [string]$Name) {
    if (Test-Path -LiteralPath $Path) { Remove-ItemProperty -LiteralPath $Path -Name $Name -ErrorAction SilentlyContinue }
}

function Test-IsAdmin {
    $id = [Security.Principal.WindowsIdentity]::GetCurrent()
    (New-Object Security.Principal.WindowsPrincipal($id)).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
}

function Test-LockedDataDir([string]$Path) {
    # True only if $Path is a real directory owned by SYSTEM/Administrators whose DACL is protected and grants
    # nothing to anyone but SYSTEM/Administrators - i.e. nothing a non-admin could have planted in it.
    $item = Get-Item -LiteralPath $Path -Force
    if (-not $item.PSIsContainer -or ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)) { return $false }
    $acl = Get-Acl -LiteralPath $Path
    $trusted = @($SidSystem, $SidAdmins)
    if ($trusted -notcontains $acl.GetOwner([Security.Principal.SecurityIdentifier]).Value) { return $false }
    if (-not $acl.AreAccessRulesProtected) { return $false }
    foreach ($ace in $acl.GetAccessRules($true, $true, [Security.Principal.SecurityIdentifier])) {
        if ($trusted -notcontains $ace.IdentityReference.Value) { return $false }
    }
    $true
}

function New-LockedDirectory([string]$Path) {
    # DACL applied atomically at creation: no window where C:\ProgramData's "Users: create" ACE applies.
    $ds = New-Object System.Security.AccessControl.DirectorySecurity
    $ds.SetAccessRuleProtection($true, $false)
    $inh = [Security.AccessControl.InheritanceFlags]'ContainerInherit, ObjectInherit'
    foreach ($sid in $SidSystem, $SidAdmins) {
        $ds.AddAccessRule((New-Object Security.AccessControl.FileSystemAccessRule(
            (New-Object Security.Principal.SecurityIdentifier($sid)), 'FullControl', $inh, 'None', 'Allow')))
    }
    $ds.SetOwner((New-Object Security.Principal.SecurityIdentifier($SidAdmins)))
    # CREATE_NEW semantics: CreateDirectory silently reuses an existing folder, so a folder someone else re-created
    # (and may hold a WRITE_DAC handle to) would be adopted. Fail instead.
    if (Test-Path -LiteralPath $Path) { throw "$Path already exists; refusing to adopt a folder NoHello did not create" }
    $info = [IO.Directory]::CreateDirectory($Path, $ds)
    if (-not (Test-LockedDataDir $info.FullName)) { throw "$Path is not locked to SYSTEM/Administrators after creation (raced?)" }
}

function Invoke-Icacls([string[]]$Arguments) {
    $out = & icacls.exe @Arguments 2>&1
    if ($LASTEXITCODE -ne 0) { throw "icacls $($Arguments -join ' ') failed (exit $LASTEXITCODE): $out" }
}

function Set-DataDirAcl([string]$Path) {
    Invoke-Icacls @($Path, '/setowner', "*$SidAdmins", '/T', '/C', '/Q')
    Invoke-Icacls @($Path, '/inheritance:r', '/grant:r', "*${SidSystem}:(OI)(CI)F", "*${SidAdmins}:(OI)(CI)F", '/Q')
    $acl = Get-Acl -LiteralPath $Path
    foreach ($ace in @($acl.Access)) {
        $sid = $ace.IdentityReference.Translate([Security.Principal.SecurityIdentifier]).Value
        if (@($SidSystem, $SidAdmins) -notcontains $sid) { [void]$acl.RemoveAccessRuleAll($ace) }
    }
    Set-Acl -LiteralPath $Path -AclObject $acl
    if (Get-ChildItem -LiteralPath $Path -Force | Select-Object -First 1) {
        Invoke-Icacls @((Join-Path $Path '*'), '/reset', '/T', '/C', '/Q')
    }
}

function Remove-ReparsePoints([string]$Root) {
    # Deletes every junction/symlink under $Root (the link itself, never its target) without following any.
    $stack = New-Object System.Collections.Stack
    $stack.Push([IO.DirectoryInfo]::new($Root))
    while ($stack.Count) {
        foreach ($fi in $stack.Pop().GetFileSystemInfos()) {
            if ($fi.Attributes -band [IO.FileAttributes]::ReparsePoint) {
                Write-Log "removing reparse point $($fi.FullName)" 'WARN'
                if ($fi -is [IO.DirectoryInfo]) { [IO.Directory]::Delete($fi.FullName, $false) } else { [IO.File]::Delete($fi.FullName) }
            }
            elseif ($fi -is [IO.DirectoryInfo]) { $stack.Push($fi) }
        }
    }
}

function Remove-TreeOrScheduleDelete([string]$Path) {
    # Never throws. Junctions are removed as links (Remove-ReparsePoints) before recursing.
    if (-not (Test-Path -LiteralPath $Path)) { return $true }
    try { Remove-ReparsePoints $Path } catch { Write-Log "reparse scan of ${Path}: $($_.Exception.Message)" 'WARN' }
    try { Remove-Item -LiteralPath $Path -Recurse -Force -ErrorAction Stop; return $true } catch { }
    & takeown.exe /F $Path /R /A /D Y 2>&1 | Out-Null
    & icacls.exe $Path /grant "*${SidAdmins}:(OI)(CI)F" /T /C /Q 2>&1 | Out-Null
    try { Remove-Item -LiteralPath $Path -Recurse -Force -ErrorAction Stop; return $true } catch { }
    foreach ($f in @(Get-ChildItem -LiteralPath $Path -Recurse -Force -File -ErrorAction SilentlyContinue)) {
        try { Remove-Item -LiteralPath $f.FullName -Force -ErrorAction Stop }
        catch { try { [NoHelloBackend.Native]::DeleteOnReboot($f.FullName) } catch { Write-Log $_.Exception.Message 'WARN' } }
    }
    $dirs = @(Get-ChildItem -LiteralPath $Path -Recurse -Force -Directory -ErrorAction SilentlyContinue |
        Sort-Object { $_.FullName.Length } -Descending) + @(Get-Item -LiteralPath $Path -Force)
    foreach ($d in $dirs) {
        try { Remove-Item -LiteralPath $d.FullName -Force -ErrorAction Stop }
        catch { try { [NoHelloBackend.Native]::DeleteOnReboot($d.FullName) } catch { } }
    }
    if (Test-Path -LiteralPath $Path) { Write-Log "$Path will be removed at next reboot" 'WARN'; return $false }
    $true
}

function Initialize-DataDir {
    if (Test-Path -LiteralPath $DataDir) {
        if (-not (Test-LockedDataDir $DataDir)) {
            # C:\ProgramData lets any user create folders: an unlocked NoHello dir cannot be trusted. Rename aside,
            # then create a fresh one ourselves. New-LockedDirectory refuses (throws) if anything re-appeared at the
            # path in between, and verifies owner + protected DACL - never adopt a folder a user could hold a handle to.
            $aside = "$DataDir.untrusted-$([DateTime]::UtcNow.Ticks)"
            Move-Item -LiteralPath $DataDir -Destination $aside
            Write-Log "$DataDir was not owned/locked by SYSTEM/Administrators; moved to $aside" 'WARN'
            New-LockedDirectory $DataDir
        }
    }
    else { New-LockedDirectory $DataDir }
    if (-not (Test-LockedDataDir $DataDir)) { throw "$DataDir is not locked to SYSTEM/Administrators" }
    Remove-ReparsePoints $DataDir
    Set-DataDirAcl $DataDir
    foreach ($d in 'faces', 'logs') { New-Item -ItemType Directory -Path (Join-Path $DataDir $d) -Force | Out-Null }
}

function Remove-V1Leftovers {
    # v1 (setup\Install-NoHello.ps1) used a ProgramData venv + downloaded models and copied setup\ into Program Files.
    # v1's Program Files\NoHello\python runtime is replaced by the installer's copy (installer [InstallDelete]).
    $removed = @()
    foreach ($p in (Join-Path $DataDir 'venv'), (Join-Path $DataDir 'tmp'), (Join-Path $InstallDir 'setup')) {
        if (Test-Path -LiteralPath $p) { [void](Remove-TreeOrScheduleDelete $p); $removed += $p }
    }
    # v1 downloaded models into ProgramData; v2 bundles them in <InstallDir>\models. Drop the v1 copy only when the
    # bundled set is present (otherwise the engine's <data-dir>\models fallback may still need it).
    $v1Models = Join-Path $DataDir 'models'
    if ((Test-Path -LiteralPath $v1Models) -and @(Get-ChildItem -LiteralPath (Join-Path $InstallDir 'models') -Filter '*.onnx' -ErrorAction SilentlyContinue).Count -gt 0) {
        [void](Remove-TreeOrScheduleDelete $v1Models); $removed += $v1Models
    }
    foreach ($p in $removed) { Write-Log "removed v1 leftover $p" }
    , $removed
}

function Get-LastJsonObject([string]$Text) {
    $lines = @($Text -split "`r?`n" | Where-Object { $_.Trim().StartsWith('{') })
    for ($i = $lines.Count - 1; $i -ge 0; $i--) {
        try { return ($lines[$i] | ConvertFrom-Json) } catch { }
    }
    $null
}

function Invoke-SystemSelfTest {
    # Runs `engine selftest` as SYSTEM - exactly the identity LogonUI uses - via a temporary scheduled task.
    # Output goes to a file inside the admin/SYSTEM-only data dir. Returns @{ExitCode; Output; Json}.
    if (-not (Test-Path -LiteralPath $PythonExe)) { throw "Python runtime missing: $PythonExe" }
    if (-not (Test-Path -LiteralPath $EnginePath)) { throw "Engine missing: $EnginePath" }
    $tmp = Join-Path $DataDir 'selftest'
    New-Item -ItemType Directory -Path $tmp -Force | Out-Null
    $out = Join-Path $tmp 'selftest-system.txt'
    $cmd = Join-Path $tmp 'selftest-system.cmd'
    Remove-Item -LiteralPath $out -Force -ErrorAction SilentlyContinue
    @(
        '@echo off'
        "`"$PythonExe`" -I -B `"$EnginePath`" selftest --data-dir `"$DataDir`" > `"$out`" 2>&1"
        ">> `"$out`" echo NOHELLO_EXIT=%ERRORLEVEL%"
    ) | Set-Content -LiteralPath $cmd -Encoding Ascii

    Unregister-ScheduledTask -TaskName $SelfTestTask -Confirm:$false -ErrorAction SilentlyContinue
    $action    = New-ScheduledTaskAction -Execute "$env:SystemRoot\System32\cmd.exe" -Argument "/d /c `"`"$cmd`"`""
    $principal = New-ScheduledTaskPrincipal -UserId $SidSystem -LogonType ServiceAccount -RunLevel Highest
    $settings  = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries -ExecutionTimeLimit (New-TimeSpan -Seconds $SelfTestTimeoutSec)
    try {
        Register-ScheduledTask -TaskName $SelfTestTask -Action $action -Principal $principal -Settings $settings -Force | Out-Null
        Start-ScheduledTask -TaskName $SelfTestTask
        $deadline = (Get-Date).AddSeconds($SelfTestTimeoutSec + 10)
        $text = ''
        while ((Get-Date) -lt $deadline) {
            Start-Sleep -Milliseconds 500
            if (Test-Path -LiteralPath $out) {
                $text = "$(Get-Content -LiteralPath $out -Raw -ErrorAction SilentlyContinue)"
                if ($text -match 'NOHELLO_EXIT=(-?\d+)') { break }
            }
        }
        $code = if ($text -match 'NOHELLO_EXIT=(-?\d+)') { [int]$Matches[1] } else { -1 }
        $body = ($text -replace 'NOHELLO_EXIT=-?\d+\s*', '').Trim()
        @{ ExitCode = $code; Output = $body; Json = (Get-LastJsonObject $body) }
    }
    finally {
        Unregister-ScheduledTask -TaskName $SelfTestTask -Confirm:$false -ErrorAction SilentlyContinue
        Remove-Item -LiteralPath $tmp -Recurse -Force -ErrorAction SilentlyContinue
    }
}

function Get-SelfTestSummary($r) {
    $msg = switch ($r.ExitCode) {
        0       { 'Camera and face engine work as SYSTEM.' }
        -1      { 'The SYSTEM selftest did not finish in time.' }
        2       { "The camera can't be opened as SYSTEM. Check Settings > Privacy & security > Camera > 'Let desktop apps access your camera', and that no other app holds the camera." }
        default { "The SYSTEM selftest failed (exit $($r.ExitCode))." }
    }
    $tail = if ($r.Output) { $o = "$($r.Output)"; if ($o.Length -gt 2000) { $o.Substring($o.Length - 2000) } else { $o } } else { '' }
    @{ exitCode = $r.ExitCode; ok = ($r.ExitCode -eq 0); message = $msg; result = $r.Json; output = $tail }
}

function Enable-Provider {
    if (-not (Test-Path -LiteralPath $DllPath)) { throw "NoHelloCP.dll not found at $DllPath" }
    if (-not (Test-Path -LiteralPath "$ClsidKey\InprocServer32")) {
        # The installer writes this; repair it if someone removed it.
        Set-RegValue $ClsidKey '(default)' 'NoHello' String
        Set-RegValue "$ClsidKey\InprocServer32" '(default)' $DllPath String
        Set-RegValue "$ClsidKey\InprocServer32" 'ThreadingModel' 'Apartment' String
        Write-Log "repaired $ClsidKey\InprocServer32"
    }
    Set-RegValue $CpRegKey '(default)' 'NoHello' String
    Set-RegValue $RegKey 'Enabled' 1 DWord
}

function Disable-Provider {
    if (Test-Path -LiteralPath $CpRegKey) { Remove-Item -LiteralPath $CpRegKey -Recurse -Force }
    if (Test-Path -LiteralPath $RegKey) { Set-RegValue $RegKey 'Enabled' 0 DWord }
}

# =========================================================================================== main
try {
    if (-not (Test-IsAdmin)) { Complete-Backend $false 'NoHello.Backend.ps1 must run elevated (as administrator).' }
    # This elevated process inherits the caller's environment; never let PYTHON*/PIP_* reach the engine.
    Get-ChildItem Env: | Where-Object { $_.Name -match '^(PYTHON|PIP_|VIRTUAL_ENV|CONDA_|__PYVENV)' } |
        ForEach-Object { Remove-Item -LiteralPath "Env:$($_.Name)" }
    Write-Log "start (InstallDir=$InstallDir, user=$([Security.Principal.WindowsIdentity]::GetCurrent().Name))"

    switch ($Action) {
        'PostInstall' {
            $hadLogDir = [IO.Directory]::Exists($LogDir)
            Initialize-DataDir
            # Lines logged before logs\ existed are only in the buffer; flush them now.
            if (-not $hadLogDir) { try { Add-Content -LiteralPath (Join-Path $LogDir 'backend.log') -Value $script:LogBuffer.ToArray() -Encoding UTF8 } catch { } }
            Write-Log "ProgramData ACL ok: $DataDir"
            $v1 = Remove-V1Leftovers

            if (-not $Version) {
                $vf = Join-Path $InstallDir 'VERSION'
                if (Test-Path -LiteralPath $vf) { $Version = (Get-Content -LiteralPath $vf -Raw).Trim() }
            }
            if (-not (Test-Path -LiteralPath $PythonwExe)) { throw "Python runtime missing: $PythonwExe" }
            Set-RegValue $RegKey 'PythonExe'  $PythonwExe String
            Set-RegValue $RegKey 'EnginePath' $EnginePath String
            if ($Version) { Set-RegValue $RegKey 'Version' $Version String }
            if ($null -eq (Get-RegValue 'TimeoutSec'))  { Set-RegValue $RegKey 'TimeoutSec' 10 DWord }
            if ($null -eq (Get-RegValue 'CameraIndex')) { Set-RegValue $RegKey 'CameraIndex' 0 DWord }
            if ($null -eq (Get-RegValue 'OnboardingComplete')) { Set-RegValue $RegKey 'OnboardingComplete' 0 DWord }

            # The tile only exists once onboarding completed. Restore it after an upgrade if it was on.
            $onboarded = [int](Get-RegValue 'OnboardingComplete' 0) -eq 1
            $reenable  = [int](Get-RegValue 'ReenableAfterUpgrade' 0) -eq 1
            Remove-RegValue $RegKey 'ReenableAfterUpgrade'
            if ($onboarded -and $reenable) { Enable-Provider; Write-Log 'credential provider re-enabled after upgrade' }
            elseif (-not $onboarded) { Disable-Provider }   # v1 half-installs / never-finished onboarding: no tile
            Write-Log "registry ok (PythonExe=$PythonwExe, Version=$Version, OnboardingComplete=$onboarded)"

            $st = Get-SelfTestSummary (Invoke-SystemSelfTest)
            Write-Log "SYSTEM selftest: exit $($st.exitCode) - $($st.message)" $(if ($st.ok) { 'INFO' } else { 'WARN' })
            $enabled = Test-Path -LiteralPath $CpRegKey
            # Install itself succeeded even if the camera check failed; the app shows the selftest outcome.
            Complete-Backend $true $(if ($st.ok) { 'Installed. Camera check passed.' } else { "Installed. Camera check: $($st.message)" }) @{
                selftest = $st; enabled = $enabled; onboardingComplete = $onboarded; removedV1 = @($v1); dataDir = $DataDir
            }
        }
        'Enable' {
            Enable-Provider
            Write-Log 'credential provider registered'
            Complete-Backend $true 'Face sign-in enabled.' @{ enabled = $true }
        }
        'Disable' {
            $was = Test-Path -LiteralPath $CpRegKey
            Disable-Provider
            if ($Upgrade -and $was) { Set-RegValue $RegKey 'ReenableAfterUpgrade' 1 DWord }
            Write-Log "credential provider unregistered (wasEnabled=$was, upgrade=$([bool]$Upgrade))"
            Complete-Backend $true 'Face sign-in disabled.' @{ enabled = $false; wasEnabled = $was }
        }
        'SystemSelfTest' {
            if (-not (Test-Path -LiteralPath $DataDir)) { Initialize-DataDir }
            $st = Get-SelfTestSummary (Invoke-SystemSelfTest)
            Write-Log "SYSTEM selftest: exit $($st.exitCode) - $($st.message)"
            Complete-Backend $st.ok $st.message @{ selftest = $st }
        }
        'Uninstall' {
            # Never throws: each step is independent; problems are collected and reported.
            $problems = New-Object System.Collections.Generic.List[string]
            $step = {
                param([string]$Name, [scriptblock]$Body)
                try { & $Body; Write-Log "$Name ok" } catch { $problems.Add("${Name}: $($_.Exception.Message)"); Write-Log "${Name}: $($_.Exception.Message)" 'WARN' }
            }
            # 1. CP registration FIRST so LogonUI stops loading the provider.
            & $step 'unregister credential provider' {
                if (Test-Path -LiteralPath $CpRegKey) { Remove-Item -LiteralPath $CpRegKey -Recurse -Force }
            }
            # HKCR CLSID is the installer's (uninsdeletekey); remove it here too in case of a v1 install / broken uninstall.
            & $step 'remove CLSID' { if (Test-Path -LiteralPath $ClsidKey) { Remove-Item -LiteralPath $ClsidKey -Recurse -Force } }
            & $step 'delete LSA secret' {
                [NoHelloBackend.Native]::DeleteSecret('L$NoHello_Password')
                if ([NoHelloBackend.Native]::SecretExists('L$NoHello_Password')) { throw 'secret still present after delete' }
            }
            & $step 'remove scheduled task' {
                Unregister-ScheduledTask -TaskName $SelfTestTask -Confirm:$false -ErrorAction SilentlyContinue
            }
            & $step 'remove HKLM\SOFTWARE\NoHello' { if (Test-Path -LiteralPath $RegKey) { Remove-Item -LiteralPath $RegKey -Recurse -Force } }
            & $step 'remove v1 leftovers in Program Files' {
                foreach ($p in (Join-Path $InstallDir 'setup')) { [void](Remove-TreeOrScheduleDelete $p) }
            }
            # Keep a copy of this run's log outside the folder we are about to delete.
            $tempLog = Join-Path ([IO.Path]::GetTempPath()) 'NoHello-uninstall.log'
            try { $script:LogBuffer | Set-Content -LiteralPath $tempLog -Encoding UTF8 } catch { }
            & $step "remove $DataDir (faces, logs, v1 venv)" {
                if (-not (Remove-TreeOrScheduleDelete $DataDir)) { throw "$DataDir partly scheduled for deletion at reboot" }
            }
            try { $script:LogBuffer | Set-Content -LiteralPath $tempLog -Encoding UTF8 } catch { }
            # Uninstall reports ok unless something security-relevant (CP registration / secret) is left behind.
            $critical = @($problems | Where-Object { $_ -match '^(unregister|delete LSA)' })
            Complete-Backend ($critical.Count -eq 0) $(if ($problems.Count) { "Removed with $($problems.Count) warning(s)." } else { 'NoHello data removed.' }) @{
                problems = @($problems); log = $tempLog
            }
        }
    }
}
catch {
    Complete-Backend $false $_.Exception.Message @{ where = "$($_.InvocationInfo.ScriptLineNumber)" }
}
