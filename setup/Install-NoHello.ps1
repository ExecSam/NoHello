#Requires -RunAsAdministrator
#Requires -Version 5.1
<#
.SYNOPSIS
    Installs NoHello (RGB-webcam face sign-in credential provider). Idempotent: safe to re-run.

.DESCRIPTION
    Steps (per docs\CONTRACT.md "Setup"):
      1. Copy NoHelloCP.dll + engine\ (+ setup\ for later uninstall) to C:\Program Files\NoHello.
      2. Create C:\ProgramData\NoHello (venv, models, faces, logs) with ACL SYSTEM + Administrators
         Full Control only (inheritance removed).
      3. Python: if the base Python lives anywhere other than Program Files / Windows (e.g. a
         per-user install under C:\Users\...), it is NOT used or executed. Instead the official
         python.org x64 runtime of the same version is downloaded from nuget.org (package "python"),
         its SHA512 checked against the NuGet catalog and python.exe's Authenticode signature
         (Python Software Foundation) verified, then installed to C:\Program Files\NoHello\python.
         Reason: the venv loads the stdlib from its base install and the engine runs as SYSTEM - a
         user-writable base (or anything planted in it before install) would be a SYSTEM
         code-execution hole. Then: venv --copies + pip install -r requirements. Every Python/pip call
         runs isolated (-I, pip --isolated --no-cache-dir; PYTHON*/PIP_* env cleared) so the invoking
         user's environment, pip.ini and pip cache cannot inject code into this elevated process.
         A pre-existing C:\ProgramData\NoHello that is not owned and locked down by SYSTEM/Administrators
         (e.g. pre-created by a non-admin process) is renamed aside and never used.
      4. Models: if engine\models.json exists ([{"name","url","sha256"}] or {"models":[...]}) each
         model is downloaded to ProgramData\NoHello\models and SHA256-verified (re-used if hash matches).
      5. Password: Read-Host -AsSecureString, validated with LogonUser(LOGON32_LOGON_INTERACTIVE),
         stored as LSA private data L$NoHello_Password. Never converted to a managed string.
      6. Registry HKLM\SOFTWARE\NoHello + credential provider registration (direct registry writes).
      7. Enrollment (interactive, as the current elevated user) unless -SkipEnroll.
      8. Selftest as the current user, then as SYSTEM via a temporary scheduled task (this proves
         SYSTEM can run the venv/runtime and open the camera - exactly what LogonUI will do).

.PARAMETER SourceDir   Repo root (contains engine\ and cp\ or NoHelloCP.dll). Default: parent of this script.
.PARAMETER User        Local account to sign in as. Default: current user.
.PARAMETER Domain      Domain for LogonUser / KERB logon. Default: computer name (local account).
.PARAMETER Python      Base python.exe whose version to use. Default: newest PEP 514 registration (HKLM, then HKCU), else
                       python.exe on PATH. Used directly only if it lives under Program Files/Windows; otherwise only
                       its version is read (file metadata, not executed) and the official runtime is downloaded.
.PARAMETER CameraIndex Camera device index written to HKLM\SOFTWARE\NoHello\CameraIndex (default 0; kept on re-run if omitted).
.PARAMETER TimeoutSec  Verify timeout written to registry (default 10).
.PARAMETER SkipEnroll  Do not run face enrollment.

.NOTES
    ======================== RECOVERY (also in setup\recovery.md) ========================
    NoHello never filters other providers: the password/PIN tiles stay available under
    "Sign-in options". If LogonUI itself breaks (crash / loop / black screen):

    A) Can still sign in:  run Uninstall-NoHello.ps1 as admin, or
         reg add HKLM\SOFTWARE\NoHello /v Enabled /t REG_DWORD /d 0 /f
    B) Safe Mode is NOT a reliable escape - registered third-party CPs still load there.
    C) Offline from WinRE (Shift+Restart > Troubleshoot > Advanced options > Command Prompt):
         dir C:\Windows\System32\config\SOFTWARE          (find the Windows volume; may be D: in WinRE)
         manage-bde -unlock C: -RecoveryPassword <key>    (only if BitLocker-encrypted)
         reg load HKLM\OFFSOFT C:\Windows\System32\config\SOFTWARE
             (load under a temporary name - HKLM\SOFTWARE in WinRE is WinRE's own hive)
         reg delete "HKLM\OFFSOFT\Microsoft\Windows\CurrentVersion\Authentication\Credential Providers\{6B1E4D8A-3C2F-4E7B-9A51-0D2C8F1E7A43}" /f
         reg delete "HKLM\OFFSOFT\Classes\CLSID\{6B1E4D8A-3C2F-4E7B-9A51-0D2C8F1E7A43}" /f
         reg add    "HKLM\OFFSOFT\NoHello" /v Enabled /t REG_DWORD /d 0 /f
         reg unload HKLM\OFFSOFT
       Quicker alternative: ren "C:\Program Files\NoHello\NoHelloCP.dll" NoHelloCP.dll.disabled
       Then reboot, sign in with password, run Uninstall-NoHello.ps1.
    =======================================================================================
#>
[CmdletBinding()]
param(
    [string]$SourceDir = (Split-Path -Parent $PSScriptRoot),
    [string]$User = $env:USERNAME,
    [string]$Domain = $env:COMPUTERNAME,
    [string]$Python,
    [ValidateRange(0, 63)][int]$CameraIndex = 0,
    [ValidateRange(3, 120)][int]$TimeoutSec = 10,
    [switch]$SkipEnroll
)

Set-StrictMode -Version 2.0
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'

. (Join-Path $PSScriptRoot 'NoHello.Lsa.ps1')

# ---------------------------------------------------------------- constants (CONTRACT.md)
$Clsid        = '{6B1E4D8A-3C2F-4E7B-9A51-0D2C8F1E7A43}'
$InstallDir   = Join-Path $env:ProgramFiles 'NoHello'
$DataDir      = Join-Path $env:ProgramData 'NoHello'
$VenvDir      = Join-Path $DataDir 'venv'
$RuntimeDir   = Join-Path $InstallDir 'python'
$EngineDir    = Join-Path $InstallDir 'engine'
$EnginePath   = Join-Path $EngineDir 'nohello_engine.py'
$DllPath      = Join-Path $InstallDir 'NoHelloCP.dll'
$RegKey       = 'HKLM:\SOFTWARE\NoHello'
$CpRegKey     = "HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Authentication\Credential Providers\$Clsid"
$ClsidKey     = "HKLM:\SOFTWARE\Classes\CLSID\$Clsid"
$SelfTestTask = 'NoHello-SystemSelfTest'
$SidSystem    = '*S-1-5-18'
$SidAdmins    = '*S-1-5-32-544'

function Write-Step([string]$Message) { Write-Host "==> $Message" -ForegroundColor Cyan }

function Invoke-Native {
    # Runs a native exe, throws on non-zero exit (or exit not in -OkCodes).
    param([Parameter(Mandatory)][string]$FilePath, [string[]]$ArgumentList = @(), [int[]]$OkCodes = @(0))
    & $FilePath @ArgumentList
    if ($OkCodes -notcontains $LASTEXITCODE) {
        throw "'$FilePath $($ArgumentList -join ' ')' failed with exit code $LASTEXITCODE"
    }
}

function Set-RegValue([string]$Path, [string]$Name, $Value, [string]$Type) {
    if (-not (Test-Path -LiteralPath $Path)) { New-Item -Path $Path -Force | Out-Null }
    New-ItemProperty -LiteralPath $Path -Name $Name -Value $Value -PropertyType $Type -Force | Out-Null
}

function Copy-FileSafe([string]$Source, [string]$Dest) {
    # Copies unless identical. If the destination is locked (e.g. DLL loaded by LogonUI),
    # renames it aside (allowed for loaded DLLs) and schedules the old copy for deletion at reboot.
    if (Test-Path -LiteralPath $Dest) {
        if ((Get-FileHash -LiteralPath $Source).Hash -eq (Get-FileHash -LiteralPath $Dest).Hash) { return }
        try { Copy-Item -LiteralPath $Source -Destination $Dest -Force; return }
        catch {
            $aside = "$Dest.$([DateTime]::UtcNow.Ticks).old"
            Write-Warning "$Dest is in use; replacing it and deleting the old copy at next reboot."
            Move-Item -LiteralPath $Dest -Destination $aside -Force
            try { [NoHello.Native]::DeleteOnReboot($aside) } catch { Write-Warning $_.Exception.Message }
        }
    }
    Copy-Item -LiteralPath $Source -Destination $Dest -Force
}

function Set-DataDirAcl([string]$Path) {
    # SYSTEM + Administrators Full Control only; no inheritance from C:\ProgramData (which grants Users read).
    Invoke-Native icacls.exe @($Path, '/setowner', $SidAdmins, '/T', '/C', '/Q') | Out-Null
    Invoke-Native icacls.exe @($Path, '/inheritance:r', '/grant:r', "${SidSystem}:(OI)(CI)F", "${SidAdmins}:(OI)(CI)F", '/Q') | Out-Null
    # Strip any explicit ACEs on the directory itself other than our two (e.g. CREATOR OWNER, the installing user).
    $acl = Get-Acl -LiteralPath $Path
    $keep = @('S-1-5-18', 'S-1-5-32-544')
    foreach ($ace in @($acl.Access)) {
        $sid = $ace.IdentityReference.Translate([System.Security.Principal.SecurityIdentifier]).Value
        if ($keep -notcontains $sid) { [void]$acl.RemoveAccessRuleAll($ace) }
    }
    Set-Acl -LiteralPath $Path -AclObject $acl
    # Children: drop explicit ACEs, inherit only from the (now locked) root.
    if (Get-ChildItem -LiteralPath $Path -Force | Select-Object -First 1) {
        Invoke-Native icacls.exe @((Join-Path $Path '*'), '/reset', '/T', '/C', '/Q') | Out-Null
    }
}

function Clear-PythonEnvironment {
    # This elevated process inherits the invoking user's environment (HKCU\Environment is writable without
    # admin): PYTHONPATH/PYTHONSTARTUP/PIP_INDEX_URL etc. would run or install attacker code as admin.
    Get-ChildItem Env: | Where-Object { $_.Name -match '^(PYTHON|PIP_|VIRTUAL_ENV|CONDA_|__PYVENV)' } |
        ForEach-Object { Remove-Item -LiteralPath "Env:$($_.Name)" }
}

function Resolve-BasePython([string]$Requested) {
    # Finds the base python.exe WITHOUT executing it (a per-user install is writable by non-admin code).
    if (-not $Requested) {
        $cands = foreach ($hive in 'HKLM:', 'HKCU:') {
            Get-ChildItem -LiteralPath "$hive\SOFTWARE\Python\PythonCore" -ErrorAction SilentlyContinue |
                Where-Object { $_.PSChildName -match '^3\.(\d+)$' } | ForEach-Object {
                    $minor = [int]$Matches[1]
                    $ip = Get-ItemProperty -LiteralPath (Join-Path $_.PSPath 'InstallPath') -ErrorAction SilentlyContinue
                    $exe = $null
                    if ($ip -and ($ip.PSObject.Properties.Name -contains 'ExecutablePath')) { $exe = $ip.ExecutablePath }
                    elseif ($ip -and $ip.'(default)') { $exe = Join-Path $ip.'(default)' 'python.exe' }
                    if ($exe -and (Test-Path -LiteralPath $exe)) { [pscustomobject]@{ Exe = $exe; Minor = $minor } }
                }
        }
        $pick = @($cands) | Sort-Object Minor -Descending | Select-Object -First 1
        if ($pick) { $Requested = $pick.Exe }
        if (-not $Requested) {
            $cmd = Get-Command python.exe -ErrorAction SilentlyContinue |
                Where-Object { $_.Source -notlike '*\WindowsApps\*' } | Select-Object -First 1
            if ($cmd) { $Requested = $cmd.Source }
        }
        if (-not $Requested) { throw 'No Python found. Install Python 3 (python.org, x64) or pass -Python <path\python.exe>.' }
    }
    if (-not (Test-Path -LiteralPath $Requested -PathType Leaf)) { throw "Python not found: $Requested" }
    $exe = [IO.Path]::GetFullPath($Requested)
    # If -Python points into a venv, follow pyvenv.cfg 'home' back to the real base install.
    $dir = Split-Path -Parent $exe
    foreach ($cfgDir in @($dir, (Split-Path -Parent $dir))) {
        $cfgFile = Join-Path $cfgDir 'pyvenv.cfg'
        if (Test-Path -LiteralPath $cfgFile) {
            $h = Select-String -LiteralPath $cfgFile -Pattern '^\s*home\s*=\s*(.+)$' | Select-Object -First 1
            if ($h) { $exe = Join-Path $h.Matches[0].Groups[1].Value.Trim() 'python.exe' }
            break
        }
    }
    if (-not (Test-Path -LiteralPath $exe -PathType Leaf)) { throw "Base Python not found: $exe" }
    $prefix = Split-Path -Parent $exe
    if ($prefix -like '*\WindowsApps\*') { throw 'Microsoft Store Python cannot be used by SYSTEM; install Python from python.org.' }
    $version = "$((Get-Item -LiteralPath $exe).VersionInfo.ProductVersion)".Trim()
    if ($version -notmatch '^3\.\d+\.\d+$') { throw "Python at $exe reports version '$version'; NoHello needs a final (non-pre-release) Python 3.x.y." }
    $protected = Test-IsProtectedPath $prefix
    if ($protected) {
        # Admin-only location: safe to run elevated (still isolated from the user's environment).
        $bits = & $exe -I -c "import struct; print(struct.calcsize('P')*8)"
        if ($LASTEXITCODE -ne 0) { throw "Could not run $exe" }
        if ("$bits".Trim() -ne '64') { throw "Python at $prefix is not 64-bit; NoHello needs x64 Python." }
    }
    [pscustomobject]@{ Prefix = $prefix; Exe = $exe; Version = $version; Protected = $protected }
}

function Install-OfficialPython([string]$Version, [string]$Dest, [string]$WorkDir) {
    # Installs the python.org x64 runtime from nuget.org package "python" into $Dest (admin-only).
    # Integrity: SHA512 from the NuGet catalog + Authenticode (Python Software Foundation) on the binaries.
    $id = "nuget:python/$Version"
    $marker = Join-Path $Dest 'nohello-runtime.txt'
    if ((Test-Path -LiteralPath $marker) -and (Test-Path -LiteralPath (Join-Path $Dest 'python.exe')) -and
        ((Get-Content -LiteralPath $marker -Raw).Trim() -eq $id)) {
        Write-Host "    runtime $id already installed"; return
    }
    [Net.ServicePointManager]::SecurityProtocol = [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12
    $reg = Invoke-RestMethod -Uri "https://api.nuget.org/v3/registration5-semver1/python/$Version.json" -UseBasicParsing
    $cat = Invoke-RestMethod -Uri $reg.catalogEntry -UseBasicParsing
    if ($cat.packageHashAlgorithm -ne 'SHA512' -or -not $cat.packageHash) { throw "NuGet catalog has no SHA512 for python $Version" }
    if ($reg.packageContent -notlike 'https://api.nuget.org/*') { throw "Unexpected package URL $($reg.packageContent)" }
    if (Test-Path -LiteralPath $WorkDir) { Remove-Item -LiteralPath $WorkDir -Recurse -Force }
    New-Item -ItemType Directory -Path $WorkDir -Force | Out-Null
    $pkg = Join-Path $WorkDir "python.$Version.nupkg"
    Invoke-WebRequest -Uri $reg.packageContent -OutFile $pkg -UseBasicParsing
    $sha = [Security.Cryptography.SHA512]::Create()
    $fs = [IO.File]::OpenRead($pkg)
    try { $got = [Convert]::ToBase64String($sha.ComputeHash($fs)) } finally { $fs.Dispose(); $sha.Dispose() }
    if ($got -ne $cat.packageHash) { throw "SHA512 mismatch for python $Version nupkg (expected $($cat.packageHash), got $got)" }

    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $rt = Join-Path $WorkDir 'rt'
    $rtFull = [IO.Path]::GetFullPath($rt).TrimEnd('\') + '\'
    $zip = [IO.Compression.ZipFile]::OpenRead($pkg)
    try {
        foreach ($e in $zip.Entries) {
            if (-not $e.FullName.StartsWith('tools/') -or $e.FullName.EndsWith('/')) { continue }
            $target = [IO.Path]::GetFullPath((Join-Path $rt ($e.FullName.Substring(6) -replace '/', '\')))
            if (-not $target.StartsWith($rtFull, [StringComparison]::OrdinalIgnoreCase)) { throw "Bad path in nupkg: $($e.FullName)" }
            New-Item -ItemType Directory -Path (Split-Path -Parent $target) -Force | Out-Null
            [IO.Compression.ZipFileExtensions]::ExtractToFile($e, $target, $true)
        }
    }
    finally { $zip.Dispose() }
    $dll = 'python{0}.dll' -f (($Version -split '\.')[0..1] -join '')
    foreach ($f in 'python.exe', 'pythonw.exe', $dll) {
        $sig = Get-AuthenticodeSignature -LiteralPath (Join-Path $rt $f)
        if ($sig.Status -ne 'Valid' -or $sig.SignerCertificate.Subject -notmatch '(^|,\s*)O=Python Software Foundation(,|$)') {
            throw "Authenticode check failed for $f in python $Version nupkg ($($sig.Status))"
        }
    }
    New-Item -ItemType Directory -Path $Dest -Force | Out-Null
    & robocopy.exe $rt $Dest /MIR /R:1 /W:1 /NFL /NDL /NJH /NJS /NP | Out-Null
    if ($LASTEXITCODE -ge 8) { throw "robocopy of Python runtime failed (exit $LASTEXITCODE)" }
    Set-Content -LiteralPath $marker -Value $id -Encoding Ascii
    Remove-Item -LiteralPath $WorkDir -Recurse -Force -ErrorAction SilentlyContinue
}

function Test-LockedDataDir([string]$Path) {
    # True only if $Path is a real directory owned by SYSTEM/Administrators whose DACL is protected and
    # grants nothing to anyone but SYSTEM/Administrators - i.e. nothing non-admin could have put in it.
    $item = Get-Item -LiteralPath $Path -Force
    if (-not $item.PSIsContainer -or ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)) { return $false }
    $acl = Get-Acl -LiteralPath $Path
    $trusted = @('S-1-5-18', 'S-1-5-32-544')
    if ($trusted -notcontains $acl.GetOwner([Security.Principal.SecurityIdentifier]).Value) { return $false }
    if (-not $acl.AreAccessRulesProtected) { return $false }
    foreach ($ace in $acl.GetAccessRules($true, $true, [Security.Principal.SecurityIdentifier])) {
        if ($trusted -notcontains $ace.IdentityReference.Value) { return $false }
    }
    $true
}

function New-LockedDirectory([string]$Path) {
    # Creates $Path with the SYSTEM + Administrators-only DACL applied atomically at creation, so there is
    # no window in which C:\ProgramData's inherited "Users: create folders" ACE applies to it.
    $ds = New-Object System.Security.AccessControl.DirectorySecurity
    $ds.SetAccessRuleProtection($true, $false)
    $inh = [Security.AccessControl.InheritanceFlags]'ContainerInherit, ObjectInherit'
    foreach ($sid in 'S-1-5-18', 'S-1-5-32-544') {
        $ds.AddAccessRule((New-Object Security.AccessControl.FileSystemAccessRule(
            (New-Object Security.Principal.SecurityIdentifier($sid)), 'FullControl', $inh, 'None', 'Allow')))
    }
    $ds.SetOwner((New-Object Security.Principal.SecurityIdentifier('S-1-5-32-544')))
    [void][IO.Directory]::CreateDirectory($Path, $ds)
}

function Remove-ReparsePoints([string]$Root) {
    # Deletes every junction/symlink under $Root (the link itself, never its target) without following any.
    $stack = New-Object System.Collections.Stack
    $stack.Push([IO.DirectoryInfo]::new($Root))
    while ($stack.Count) {
        foreach ($fi in $stack.Pop().GetFileSystemInfos()) {
            if ($fi.Attributes -band [IO.FileAttributes]::ReparsePoint) {
                Write-Warning "Removing reparse point $($fi.FullName)"
                if ($fi -is [IO.DirectoryInfo]) { [IO.Directory]::Delete($fi.FullName, $false) } else { [IO.File]::Delete($fi.FullName) }
            }
            elseif ($fi -is [IO.DirectoryInfo]) { $stack.Push($fi) }
        }
    }
}

function Test-IsProtectedPath([string]$Path) {
    $full = [IO.Path]::GetFullPath($Path).TrimEnd('\') + '\'
    foreach ($root in @($env:ProgramFiles, $env:SystemRoot)) {
        if ($root -and $full.StartsWith(([IO.Path]::GetFullPath($root).TrimEnd('\') + '\'), [StringComparison]::OrdinalIgnoreCase)) { return $true }
    }
    $false
}

function Get-ModelManifest([string]$Path) {
    $j = Get-Content -LiteralPath $Path -Raw | ConvertFrom-Json
    if ($j.PSObject.Properties.Name -contains 'models') { $j = $j.models }
    foreach ($m in @($j)) {
        $name = if ($m.PSObject.Properties.Name -contains 'name') { $m.name } else { $m.file }
        if (-not $name -or -not $m.url -or -not $m.sha256) { throw "Bad entry in ${Path}: needs name/file, url, sha256" }
        if ($name -match '[\\/:]|\.\.') { throw "Bad model file name '$name' in $Path" }
        [pscustomobject]@{ Name = $name; Url = $m.url; Sha256 = $m.sha256.ToUpperInvariant() }
    }
}

function Invoke-SystemSelfTest {
    # Runs `engine selftest` as SYSTEM via a temporary scheduled task; returns @{ExitCode; Output}.
    param([string]$PythonExe, [int]$WaitSec = 180)
    $tmp = Join-Path $DataDir 'tmp'          # admin/SYSTEM-only (inherits the locked ACL)
    New-Item -ItemType Directory -Path $tmp -Force | Out-Null
    $out = Join-Path $tmp 'selftest-system.txt'
    $cmd = Join-Path $tmp 'selftest-system.cmd'
    Remove-Item -LiteralPath $out -Force -ErrorAction SilentlyContinue
    @(
        '@echo off'
        "`"$PythonExe`" -I `"$EnginePath`" selftest --data-dir `"$DataDir`" > `"$out`" 2>&1"
        ">> `"$out`" echo NOHELLO_EXIT=%ERRORLEVEL%"   # redirect first: "...=2>>" would redirect stderr
    ) | Set-Content -LiteralPath $cmd -Encoding Ascii

    Unregister-ScheduledTask -TaskName $SelfTestTask -Confirm:$false -ErrorAction SilentlyContinue
    $action    = New-ScheduledTaskAction -Execute "$env:SystemRoot\System32\cmd.exe" -Argument "/d /c `"`"$cmd`"`""
    $principal = New-ScheduledTaskPrincipal -UserId 'S-1-5-18' -LogonType ServiceAccount -RunLevel Highest
    $settings  = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries -ExecutionTimeLimit (New-TimeSpan -Seconds $WaitSec)
    try {
        Register-ScheduledTask -TaskName $SelfTestTask -Action $action -Principal $principal -Settings $settings -Force | Out-Null
        Start-ScheduledTask -TaskName $SelfTestTask
        $deadline = (Get-Date).AddSeconds($WaitSec + 10)
        $text = ''
        while ((Get-Date) -lt $deadline) {
            Start-Sleep -Milliseconds 500
            if (Test-Path -LiteralPath $out) {
                $text = Get-Content -LiteralPath $out -Raw -ErrorAction SilentlyContinue
                if ($text -match 'NOHELLO_EXIT=(-?\d+)') { break }
            }
        }
        $code = if ($text -match 'NOHELLO_EXIT=(-?\d+)') { [int]$Matches[1] } else { -1 }
        @{ ExitCode = $code; Output = ($text -replace 'NOHELLO_EXIT=-?\d+\s*', '').Trim() }
    }
    finally {
        Unregister-ScheduledTask -TaskName $SelfTestTask -Confirm:$false -ErrorAction SilentlyContinue
        Remove-Item -LiteralPath $cmd, $out -Force -ErrorAction SilentlyContinue
    }
}

# ======================================================================== 0. preflight
Write-Step 'Preflight'
Clear-PythonEnvironment
if (-not [Environment]::Is64BitOperatingSystem -or -not [Environment]::Is64BitProcess) {
    throw 'Run from 64-bit PowerShell on 64-bit Windows.'
}
$SourceDir = (Resolve-Path -LiteralPath $SourceDir).ProviderPath
$srcEngine = Join-Path $SourceDir 'engine'
foreach ($f in 'nohello_engine.py', 'requirements.txt') {
    if (-not (Test-Path -LiteralPath (Join-Path $srcEngine $f))) { throw "Missing $srcEngine\$f" }
}
$srcDll = @(
    (Join-Path $SourceDir 'NoHelloCP.dll')
    (Join-Path $SourceDir 'cp\x64\Release\NoHelloCP.dll')
    (Join-Path $SourceDir 'cp\build\Release\NoHelloCP.dll')
) | Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
if (-not $srcDll) {
    $srcDll = Get-ChildItem -LiteralPath $SourceDir -Recurse -Filter 'NoHelloCP.dll' -File -ErrorAction SilentlyContinue |
        Where-Object { $_.FullName -notlike "$InstallDir\*" } |
        Sort-Object LastWriteTime -Descending | Select-Object -First 1 -ExpandProperty FullName
}
if (-not $srcDll) { throw "NoHelloCP.dll not found under $SourceDir - build cp\ (x64 Release) first." }

try { $localUser = Get-LocalUser -Name $User } catch { throw "'$User' is not a local account on this PC. NoHello supports local accounts (incl. Microsoft-account-linked local accounts)." }
if (-not $localUser.Enabled) { throw "Local account '$User' is disabled." }
$userSid = $localUser.SID.Value
$base = Resolve-BasePython $Python
Write-Host "    user=$User ($userSid) domain=$Domain python=$($base.Exe) [$($base.Version)] dll=$srcDll"

# Ask for the password up front so the long pip step doesn't block on it later.
Write-Step "Password for $Domain\$User (validated with LogonUser, stored in LSA as L`$NoHello_Password)"
$password = $null
for ($i = 1; $i -le 3 -and -not $password; $i++) {
    $candidate = Read-Host -AsSecureString "Windows password for '$User' (attempt $i/3)"
    if ($candidate.Length -eq 0) { Write-Warning 'Empty password - NoHello needs the account password (not the PIN).'; $candidate.Dispose(); continue }
    $err = Test-NoHelloCredential -User $User -Domain $Domain -Password $candidate
    if ($err -eq 0) { $password = $candidate }
    else {
        $candidate.Dispose()
        $msg = (New-Object System.ComponentModel.Win32Exception($err)).Message
        Write-Warning "LogonUser rejected the password: $msg (error $err). Use the account password, not the PIN."
    }
}
if (-not $password) { throw 'Password validation failed 3 times; nothing was changed by the password step.' }

try {
    # ==================================================================== 1. program files
    Write-Step "Copying files to $InstallDir"
    New-Item -ItemType Directory -Path $InstallDir, $EngineDir -Force | Out-Null
    Copy-FileSafe $srcDll $DllPath
    Get-ChildItem -LiteralPath $srcEngine -Recurse -File |
        Where-Object { $_.FullName -notmatch '\\(__pycache__|\.venv|venv|tests?|\.pytest_cache)\\' -and $_.Extension -ne '.pyc' } |
        ForEach-Object {
            $rel = $_.FullName.Substring($srcEngine.Length).TrimStart('\')
            $dst = Join-Path $EngineDir $rel
            New-Item -ItemType Directory -Path (Split-Path -Parent $dst) -Force | Out-Null
            Copy-FileSafe $_.FullName $dst
        }
    $setupDst = Join-Path $InstallDir 'setup'
    New-Item -ItemType Directory -Path $setupDst -Force | Out-Null
    foreach ($f in 'Uninstall-NoHello.ps1', 'NoHello.Lsa.ps1', 'recovery.md') {
        $s = Join-Path $PSScriptRoot $f
        if (Test-Path -LiteralPath $s) { Copy-FileSafe $s (Join-Path $setupDst $f) }
    }

    # ==================================================================== 2. programdata + ACL
    Write-Step "Creating $DataDir (ACL: SYSTEM + Administrators only)"
    if (Test-Path -LiteralPath $DataDir) {
        if (-not (Test-LockedDataDir $DataDir)) {
            # Not created/locked by an earlier NoHello install (C:\ProgramData lets any user create folders):
            # nothing in it can be trusted. Rename it aside (a rename never follows junctions inside it).
            $aside = "$DataDir.untrusted-$([DateTime]::UtcNow.Ticks)"
            Write-Warning "$DataDir already exists but is not owned/locked by SYSTEM/Administrators; moving it to $aside and starting clean. Inspect and delete that folder manually."
            Move-Item -LiteralPath $DataDir -Destination $aside
        }
        else { Remove-ReparsePoints $DataDir }
    }
    if (-not (Test-Path -LiteralPath $DataDir)) { New-LockedDirectory $DataDir }
    Set-DataDirAcl $DataDir
    foreach ($d in 'models', 'faces', 'logs') { New-Item -ItemType Directory -Path (Join-Path $DataDir $d) -Force | Out-Null }

    # ==================================================================== 3. python runtime + venv
    $venvBase = $base
    if (-not $base.Protected) {
        Write-Step "Installing official Python $($base.Version) runtime -> $RuntimeDir ($($base.Prefix) is user-writable; it is not copied or run)"
        Install-OfficialPython -Version $base.Version -Dest $RuntimeDir -WorkDir (Join-Path $DataDir 'tmp\pyrt')
        $venvBase = [pscustomobject]@{ Prefix = $RuntimeDir; Exe = (Join-Path $RuntimeDir 'python.exe'); Version = $base.Version; Protected = $true }
        & $venvBase.Exe -I -c 'import encodings, ssl, venv, ensurepip' 2>&1 | Out-Null
        if ($LASTEXITCODE -ne 0) { throw "Python runtime at $RuntimeDir is not usable" }
    }
    elseif ((Test-Path -LiteralPath $RuntimeDir) -and ($base.Prefix.TrimEnd('\') -ne $RuntimeDir)) {
        Remove-Item -LiteralPath $RuntimeDir -Recurse -Force   # stale copy from an earlier install
    }

    $venvPy  = Join-Path $VenvDir 'Scripts\python.exe'
    $venvPyw = Join-Path $VenvDir 'Scripts\pythonw.exe'
    $cfg     = Join-Path $VenvDir 'pyvenv.cfg'
    $rebuild = $true
    if ((Test-Path -LiteralPath $venvPy) -and (Test-Path -LiteralPath $cfg)) {
        $homeLine = Select-String -LiteralPath $cfg -Pattern '^\s*home\s*=\s*(.+)$' | Select-Object -First 1
        $verLine  = Select-String -LiteralPath $cfg -Pattern '^\s*version(_info)?\s*=\s*(.+)$' | Select-Object -First 1
        if ($homeLine -and ($homeLine.Matches[0].Groups[1].Value.Trim().TrimEnd('\') -eq $venvBase.Prefix.TrimEnd('\')) -and
            $verLine -and ($verLine.Matches[0].Groups[2].Value.Trim() -eq $venvBase.Version)) {
            & $venvPy -I -c 'import sys' 2>&1 | Out-Null
            $rebuild = ($LASTEXITCODE -ne 0)
        }
    }
    if ($rebuild) {
        Write-Step "Creating venv $VenvDir (--copies) from $($venvBase.Exe)"
        if (Test-Path -LiteralPath $VenvDir) { Remove-Item -LiteralPath $VenvDir -Recurse -Force }
        Invoke-Native $venvBase.Exe @('-I', '-m', 'venv', '--copies', $VenvDir)
    }
    else { Write-Step "Re-using venv $VenvDir" }

    Write-Step 'pip install -r engine\requirements.txt'
    # --isolated: ignore PIP_* env + the user's pip.ini; --no-cache-dir: the user's pip cache is user-writable.
    $pipArgs = @('-I', '-m', 'pip', 'install', '--isolated', '--no-cache-dir', '--disable-pip-version-check',
                 '--index-url', 'https://pypi.org/simple', '--quiet')
    Invoke-Native $venvPy ($pipArgs + @('--upgrade', 'pip'))
    Invoke-Native $venvPy ($pipArgs + @('-r', (Join-Path $EngineDir 'requirements.txt')))

    # ==================================================================== 4. models
    $manifest = Join-Path $EngineDir 'models.json'
    if (Test-Path -LiteralPath $manifest) {
        Write-Step 'Downloading / verifying models (SHA256-pinned)'
        [Net.ServicePointManager]::SecurityProtocol = [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12
        foreach ($m in Get-ModelManifest $manifest) {
            $dst = Join-Path $DataDir "models\$($m.Name)"
            if ((Test-Path -LiteralPath $dst) -and (Get-FileHash -LiteralPath $dst -Algorithm SHA256).Hash -eq $m.Sha256) {
                Write-Host "    $($m.Name): OK (cached)"; continue
            }
            $part = "$dst.part"
            Invoke-WebRequest -Uri $m.Url -OutFile $part -UseBasicParsing
            $h = (Get-FileHash -LiteralPath $part -Algorithm SHA256).Hash
            if ($h -ne $m.Sha256) {
                Remove-Item -LiteralPath $part -Force
                throw "SHA256 mismatch for $($m.Name): expected $($m.Sha256), got $h"
            }
            Move-Item -LiteralPath $part -Destination $dst -Force
            Write-Host "    $($m.Name): downloaded + verified"
        }
    }
    else { Write-Warning "No engine\models.json manifest; assuming the engine provisions its own models." }

    # ==================================================================== 5. LSA secret
    Write-Step 'Storing password in LSA private data'
    Set-NoHelloLsaSecret -Password $password
    if (-not (Test-NoHelloLsaSecret)) { throw 'LSA secret did not read back.' }
}
finally {
    if ($password) { $password.Dispose() }
    $password = $null
}

# ======================================================================== 6. registry + CP registration
Write-Step 'Writing HKLM\SOFTWARE\NoHello'
$cameraToWrite = $CameraIndex
if (-not $PSBoundParameters.ContainsKey('CameraIndex')) {
    $existing = Get-ItemProperty -LiteralPath $RegKey -Name CameraIndex -ErrorAction SilentlyContinue
    if ($existing) { $cameraToWrite = [int]$existing.CameraIndex }
}
Set-RegValue $RegKey 'Username'    $User         String
Set-RegValue $RegKey 'Domain'      $Domain       String
Set-RegValue $RegKey 'PythonExe'   $venvPyw      String
Set-RegValue $RegKey 'EnginePath'  $EnginePath   String
Set-RegValue $RegKey 'TimeoutSec'  $TimeoutSec   DWord
Set-RegValue $RegKey 'CameraIndex' $cameraToWrite DWord
Set-RegValue $RegKey 'Enabled'     1             DWord

Write-Step "Registering credential provider $Clsid"
Set-RegValue $ClsidKey '(default)' 'NoHello' String
Set-RegValue "$ClsidKey\InprocServer32" '(default)' $DllPath String
Set-RegValue "$ClsidKey\InprocServer32" 'ThreadingModel' 'Apartment' String
Set-RegValue $CpRegKey '(default)' 'NoHello' String

# ======================================================================== 7. enrollment
$facesFile = Join-Path $DataDir "faces\$User.npz"
if (-not $SkipEnroll) {
    Write-Step "Enrolling face for $User (a camera preview window will open)"
    & $venvPy -I $EnginePath enroll --user $User --data-dir $DataDir
    if ($LASTEXITCODE -ne 0) { throw "Enrollment failed (exit $LASTEXITCODE). Re-run the installer or: `"$venvPy`" `"$EnginePath`" enroll --user $User" }
}
if (-not (Test-Path -LiteralPath $facesFile)) { Write-Warning "No enrolled face at $facesFile - the tile will report 'not enrolled' until you enroll." }

# ======================================================================== 8. selftests
$failed = $false
Write-Step 'Selftest (current user)'
& $venvPy -I $EnginePath selftest --data-dir $DataDir
if ($LASTEXITCODE -ne 0) { Write-Warning "Selftest as $env:USERNAME failed (exit $LASTEXITCODE)."; $failed = $true }

Write-Step 'Selftest as SYSTEM (scheduled task) - this is how LogonUI will run the engine'
$sys = Invoke-SystemSelfTest -PythonExe $venvPy
Write-Host $sys.Output
if ($sys.ExitCode -ne 0) {
    $failed = $true
    if ($sys.ExitCode -eq -1) { Write-Warning 'SYSTEM selftest did not finish in time / produced no result.' }
    else { Write-Warning "SYSTEM selftest failed (exit $($sys.ExitCode)). Exit 2 = camera not reachable as SYSTEM (check Settings > Privacy > Camera > 'Let desktop apps access your camera')." }
}

if ($failed) {
    Write-Warning 'NoHello is installed but a selftest failed - face sign-in will likely not work. Password/PIN sign-in is unaffected.'
    exit 1
}
Write-Host "`nNoHello installed. Lock the PC (Win+L) to try it. Password/PIN remain available under 'Sign-in options'." -ForegroundColor Green
Write-Host "Recovery instructions: $InstallDir\setup\recovery.md"
