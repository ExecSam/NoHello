#Requires -RunAsAdministrator
#Requires -Version 5.1
<#
.SYNOPSIS
    Removes NoHello completely. Safe to run repeatedly (every step tolerates "already gone").

.DESCRIPTION
    Order matters: the credential provider is unregistered FIRST so LogonUI stops loading it,
    then the LSA secret (the stored password) is deleted, then registry, ProgramData and
    Program Files. Files that are locked (e.g. NoHelloCP.dll still loaded by LogonUI) are
    scheduled for deletion at next reboot.

.NOTES
    ======================== RECOVERY (also in setup\recovery.md) ========================
    If you cannot sign in at all (LogonUI crash/loop), you cannot run this script. Instead,
    from WinRE (Shift+Restart > Troubleshoot > Advanced options > Command Prompt):
         dir C:\Windows\System32\config\SOFTWARE          (find the Windows volume; may be D: in WinRE)
         manage-bde -unlock C: -RecoveryPassword <key>    (only if BitLocker-encrypted)
         reg load HKLM\OFFSOFT C:\Windows\System32\config\SOFTWARE
             (load under a temporary name - HKLM\SOFTWARE in WinRE is WinRE's own hive)
         reg delete "HKLM\OFFSOFT\Microsoft\Windows\CurrentVersion\Authentication\Credential Providers\{6B1E4D8A-3C2F-4E7B-9A51-0D2C8F1E7A43}" /f
         reg delete "HKLM\OFFSOFT\Classes\CLSID\{6B1E4D8A-3C2F-4E7B-9A51-0D2C8F1E7A43}" /f
         reg add    "HKLM\OFFSOFT\NoHello" /v Enabled /t REG_DWORD /d 0 /f
         reg unload HKLM\OFFSOFT
       Quicker alternative: ren "C:\Program Files\NoHello\NoHelloCP.dll" NoHelloCP.dll.disabled
    Safe Mode is NOT a reliable escape - registered third-party CPs still load there.
    Reboot, sign in with password/PIN, then run this script to remove the rest
    (LSA secret, ProgramData, registry).
    =======================================================================================
#>
[CmdletBinding()]
param()

Set-StrictMode -Version 2.0
$ErrorActionPreference = 'Stop'

$Clsid      = '{6B1E4D8A-3C2F-4E7B-9A51-0D2C8F1E7A43}'
$InstallDir = Join-Path $env:ProgramFiles 'NoHello'
$DataDir    = Join-Path $env:ProgramData 'NoHello'
$Keys       = @(
    "HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Authentication\Credential Providers\$Clsid"
    "HKLM:\SOFTWARE\Classes\CLSID\$Clsid"
    'HKLM:\SOFTWARE\NoHello'
)
$script:Problems = 0

function Write-Step([string]$Message) { Write-Host "==> $Message" -ForegroundColor Cyan }
function Write-Problem([string]$Message) { Write-Warning $Message; $script:Problems++ }

# The helper sits next to this script (repo copy or Program Files\NoHello\setup). PowerShell reads
# scripts fully before running them, so deleting that folder later in this script is fine.
$lsaHelper = Join-Path $PSScriptRoot 'NoHello.Lsa.ps1'
$haveLsa = $false
if (Test-Path -LiteralPath $lsaHelper) {
    try { . $lsaHelper; $haveLsa = $true } catch { Write-Problem "Could not load NoHello.Lsa.ps1: $($_.Exception.Message)" }
}
else { Write-Problem "NoHello.Lsa.ps1 not found next to this script; the LSA secret L`$NoHello_Password cannot be removed." }

function Remove-TreeOrScheduleDelete([string]$Path) {
    if (-not (Test-Path -LiteralPath $Path)) { return }
    # Take ownership + grant Administrators so a locked-down ACL can't block us.
    & takeown.exe /F $Path /R /A /D Y 2>&1 | Out-Null
    & icacls.exe $Path /grant '*S-1-5-32-544:(OI)(CI)F' /T /C /Q 2>&1 | Out-Null
    try { Remove-Item -LiteralPath $Path -Recurse -Force -ErrorAction Stop; return }
    catch { Write-Verbose "Remove-Item: $($_.Exception.Message)" }
    if (-not (Test-Path -LiteralPath $Path)) { return }
    # Something is locked (typically NoHelloCP.dll loaded by LogonUI): delete what we can, schedule the rest.
    $leftFiles = @(Get-ChildItem -LiteralPath $Path -Recurse -Force -File -ErrorAction SilentlyContinue)
    foreach ($f in $leftFiles) {
        try { Remove-Item -LiteralPath $f.FullName -Force -ErrorAction Stop }
        catch {
            if ($haveLsa) {
                try { [NoHello.Native]::DeleteOnReboot($f.FullName) } catch { Write-Problem $_.Exception.Message }
            }
            else { Write-Problem "Locked, delete manually after reboot: $($f.FullName)" }
        }
    }
    $dirs = @(Get-ChildItem -LiteralPath $Path -Recurse -Force -Directory -ErrorAction SilentlyContinue |
        Sort-Object { $_.FullName.Length } -Descending) + @(Get-Item -LiteralPath $Path -Force)
    foreach ($d in $dirs) {
        try { Remove-Item -LiteralPath $d.FullName -Force -ErrorAction Stop }
        catch { if ($haveLsa) { try { [NoHello.Native]::DeleteOnReboot($d.FullName) } catch { Write-Verbose $_.Exception.Message } } }
    }
    if (Test-Path -LiteralPath $Path) { Write-Warning "$Path will be finished off at next reboot." }
}

Write-Step 'Unregistering credential provider'
foreach ($k in $Keys[0..1]) {
    if (Test-Path -LiteralPath $k) {
        try { Remove-Item -LiteralPath $k -Recurse -Force } catch { Write-Problem "Could not delete ${k}: $($_.Exception.Message)" }
    }
}

Write-Step 'Deleting LSA secret L$NoHello_Password'
if ($haveLsa) {
    try { Remove-NoHelloLsaSecret; if (Test-NoHelloLsaSecret) { Write-Problem 'LSA secret still present after delete.' } }
    catch { Write-Problem "LSA delete failed: $($_.Exception.Message)" }
}

Write-Step 'Removing leftover scheduled task'
Unregister-ScheduledTask -TaskName 'NoHello-SystemSelfTest' -Confirm:$false -ErrorAction SilentlyContinue

Write-Step 'Removing HKLM\SOFTWARE\NoHello'
if (Test-Path -LiteralPath $Keys[2]) {
    try { Remove-Item -LiteralPath $Keys[2] -Recurse -Force } catch { Write-Problem "Could not delete $($Keys[2]): $($_.Exception.Message)" }
}

Write-Step "Removing $DataDir (venv, models, enrolled faces, logs)"
Remove-TreeOrScheduleDelete $DataDir

Write-Step "Removing $InstallDir"
Remove-TreeOrScheduleDelete $InstallDir

if ($script:Problems -gt 0) { Write-Warning "Uninstall finished with $($script:Problems) problem(s) - see warnings above."; exit 1 }
Write-Host "`nNoHello removed." -ForegroundColor Green
