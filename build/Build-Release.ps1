#Requires -Version 5.1
<#
.SYNOPSIS
    Builds the NoHello release: dist\payload (exact install layout) and dist\NoHello-Setup-<ver>.exe.
    Runs unelevated. See docs\CONTRACT-v2.md "Build".

.DESCRIPTION
      1. CP     cp\build.cmd ship                       -> cp\bin\x64\Release\NoHelloCP.dll
      2. App    dotnet build app\<proj>.csproj -c Release (net48)   (or -AppDir <prebuilt output>)
      3. Stage  dist\payload\
                  python\   official CPython (NuGet "python" <PythonVersion>): SHA512 checked against the nuget.org
                            catalog, Authenticode (Python Software Foundation) checked on python.exe/pythonw.exe/
                            pythonXY.dll; pip bootstrapped with ensurepip, engine requirements installed straight into
                            the runtime with --only-binary :all:, then pip removed again.
                  engine\   nohello_engine.py, models.json
                  models\   every model in engine\models.json, fetched into build\cache\models, SHA256-verified
                  backend\  NoHello.Backend.ps1
                  NoHelloCP.dll, NoHello.exe (+ app files), VERSION, LICENSE, RECOVERY.md
      4. ISCC   installer\NoHello.iss -> dist\NoHello-Setup-<ver>.exe (+ .sha256)

    Downloads are cached in build\cache (git-ignored); hashes are re-checked on every build.

.EXAMPLE
    .\build\Build-Release.ps1
    .\build\Build-Release.ps1 -SkipCp -AppDir D:\somewhere\app-out   # reuse a built DLL / prebuilt app
#>
[CmdletBinding()]
param(
    [string]$PythonVersion = '3.14.10',
    [switch]$SkipCp,                 # use the existing cp\bin\x64\Release\NoHelloCP.dll
    [string]$AppDir,                 # prebuilt app output folder (contains NoHello.exe); skips dotnet build
    [switch]$SkipInstaller,          # stage dist\payload only
    [switch]$Offline                 # reuse verified cache without contacting nuget.org (catalog hash cached)
)

Set-StrictMode -Version 2.0
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
[Net.ServicePointManager]::SecurityProtocol = [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12

$Root    = Split-Path -Parent $PSScriptRoot
$Cache   = Join-Path $PSScriptRoot 'cache'
$Dist    = Join-Path $Root 'dist'
$Payload = Join-Path $Dist 'payload'
$Version = (Get-Content -LiteralPath (Join-Path $Root 'VERSION') -Raw).Trim()
if ($Version -notmatch '^\d+\.\d+\.\d+$') { throw "VERSION must be x.y.z, got '$Version'" }

# Build-time Python must not pick up the developer's environment (PYTHONPATH, pip.ini via PIP_*, ...).
Get-ChildItem Env: | Where-Object { $_.Name -match '^(PYTHON|PIP_|VIRTUAL_ENV|CONDA_|__PYVENV)' } |
    ForEach-Object { Remove-Item -LiteralPath "Env:$($_.Name)" }

function Write-Step([string]$m) { Write-Host "==> $m" -ForegroundColor Cyan }

function Invoke-Native {
    param([Parameter(Mandatory)][string]$FilePath, [string[]]$ArgumentList = @())
    # Native stderr (e.g. vcvars' "vswhere.exe not recognized" noise) must not become a terminating error when this
    # script's output is redirected (PS 5.1 wraps redirected stderr in ErrorRecords); the exit code decides.
    $eap = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
    try { & $FilePath @ArgumentList 2>&1 | ForEach-Object { "$_" } } finally { $ErrorActionPreference = $eap }
    if ($LASTEXITCODE -ne 0) { throw "'$FilePath $($ArgumentList -join ' ')' failed with exit code $LASTEXITCODE" }
}

function Copy-Tree([string]$From, [string]$To, [string[]]$ExcludeDirs = @(), [string[]]$ExcludeFiles = @()) {
    New-Item -ItemType Directory -Path $To -Force | Out-Null
    $a = @($From, $To, '/E', '/R:1', '/W:1', '/NFL', '/NDL', '/NJH', '/NJS', '/NP')
    if ($ExcludeDirs.Count)  { $a += '/XD'; $a += $ExcludeDirs }
    if ($ExcludeFiles.Count) { $a += '/XF'; $a += $ExcludeFiles }
    & robocopy.exe @a | Out-Null
    if ($LASTEXITCODE -ge 8) { throw "robocopy $From -> $To failed (exit $LASTEXITCODE)" }
    $global:LASTEXITCODE = 0
}

function Get-Sha512Base64([string]$Path) {
    $sha = [Security.Cryptography.SHA512]::Create(); $fs = [IO.File]::OpenRead($Path)
    try { [Convert]::ToBase64String($sha.ComputeHash($fs)) } finally { $fs.Dispose(); $sha.Dispose() }
}

# ----------------------------------------------------------------------------------------------- python runtime
function Get-PythonRuntime([string]$Ver) {
    # Returns the folder of the verified, extracted NuGet runtime (build\cache\python-<ver>\tools).
    $dir   = Join-Path $Cache "python-$Ver"
    $pkg   = Join-Path $dir "python.$Ver.nupkg"
    $hashF = Join-Path $dir 'catalog-sha512.txt'
    $rt    = Join-Path $dir 'tools'
    New-Item -ItemType Directory -Path $dir -Force | Out-Null

    if ($Offline) {
        if (-not (Test-Path -LiteralPath $hashF)) { throw '-Offline: no cached catalog hash; run once online.' }
        $expected = (Get-Content -LiteralPath $hashF -Raw).Trim()
        $url = $null
    }
    else {
        $reg = Invoke-RestMethod -Uri "https://api.nuget.org/v3/registration5-semver1/python/$Ver.json" -UseBasicParsing
        $cat = Invoke-RestMethod -Uri $reg.catalogEntry -UseBasicParsing
        if ($cat.packageHashAlgorithm -ne 'SHA512' -or -not $cat.packageHash) { throw "nuget.org catalog has no SHA512 for python $Ver" }
        if ($reg.packageContent -notlike 'https://api.nuget.org/*') { throw "Unexpected package URL $($reg.packageContent)" }
        $expected = $cat.packageHash
        $url = $reg.packageContent
        Set-Content -LiteralPath $hashF -Value $expected -Encoding Ascii
    }
    if (-not (Test-Path -LiteralPath $pkg) -or (Get-Sha512Base64 $pkg) -ne $expected) {
        if (-not $url) { throw "-Offline: cached $pkg missing or hash mismatch" }
        Write-Host "    downloading $url"
        Invoke-WebRequest -Uri $url -OutFile "$pkg.part" -UseBasicParsing
        $got = Get-Sha512Base64 "$pkg.part"
        if ($got -ne $expected) { Remove-Item -LiteralPath "$pkg.part" -Force; throw "SHA512 mismatch for python $Ver nupkg (catalog $expected, got $got)" }
        Move-Item -LiteralPath "$pkg.part" -Destination $pkg -Force
        if (Test-Path -LiteralPath $rt) { Remove-Item -LiteralPath $rt -Recurse -Force }
    }
    Write-Host "    python $Ver nupkg SHA512 matches nuget.org catalog"

    # Always re-extract into a clean folder (cheap) so nothing stale or modified in the cache is shipped.
    if (Test-Path -LiteralPath $rt) { Remove-Item -LiteralPath $rt -Recurse -Force }
    Add-Type -AssemblyName System.IO.Compression.FileSystem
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

    $dll = 'python{0}.dll' -f (($Ver -split '\.')[0..1] -join '')
    foreach ($f in 'python.exe', 'pythonw.exe', $dll) {
        $p = Join-Path $rt $f
        if (-not (Test-Path -LiteralPath $p)) { throw "python $Ver nupkg has no $f" }
        $sig = Get-AuthenticodeSignature -LiteralPath $p
        if ($sig.Status -ne 'Valid' -or $sig.SignerCertificate.Subject -notmatch '(^|,\s*)O=Python Software Foundation(,|$)') {
            throw "Authenticode check failed for $f ($($sig.Status), $($sig.SignerCertificate.Subject))"
        }
    }
    Write-Host "    Authenticode OK (Python Software Foundation): python.exe, pythonw.exe, $dll"
    $rt
}

# ----------------------------------------------------------------------------------------------- models
function Get-Models {
    # engine\models.json: { "models": { "<key>": { "file", "url", "sha256", ... } } }  (a dict, NOT a list)
    $manifest = Get-Content -LiteralPath (Join-Path $Root 'engine\models.json') -Raw | ConvertFrom-Json
    $dir = Join-Path $Cache 'models'
    New-Item -ItemType Directory -Path $dir -Force | Out-Null
    $out = @()
    foreach ($prop in $manifest.models.PSObject.Properties) {
        $m = $prop.Value
        $file = [string]$m.file; $want = ([string]$m.sha256).ToUpperInvariant()
        if (-not $file -or $file -match '[\\/:]|\.\.' -or $want -notmatch '^[0-9A-F]{64}$' -or -not $m.url) { throw "Bad models.json entry '$($prop.Name)'" }
        $dst = Join-Path $dir $file
        if ((Test-Path -LiteralPath $dst) -and (Get-FileHash -LiteralPath $dst -Algorithm SHA256).Hash -eq $want) {
            Write-Host "    $file OK (cached)"
        }
        else {
            if ($Offline) { throw "-Offline: model $file not cached" }
            Invoke-WebRequest -Uri $m.url -OutFile "$dst.part" -UseBasicParsing
            $got = (Get-FileHash -LiteralPath "$dst.part" -Algorithm SHA256).Hash
            if ($got -ne $want) { Remove-Item -LiteralPath "$dst.part" -Force; throw "SHA256 mismatch for $file (want $want, got $got)" }
            Move-Item -LiteralPath "$dst.part" -Destination $dst -Force
            Write-Host "    $file downloaded + SHA256 verified"
        }
        $out += $dst
    }
    $out
}

# ----------------------------------------------------------------------------------------------- tools
function Find-Iscc {
    $c = @(
        (Join-Path ${env:ProgramFiles(x86)} 'Inno Setup 6\ISCC.exe')
        (Join-Path $env:ProgramFiles 'Inno Setup 6\ISCC.exe')
        (Join-Path $env:LOCALAPPDATA 'Programs\Inno Setup 6\ISCC.exe')
    ) | Where-Object { $_ -and (Test-Path -LiteralPath $_) } | Select-Object -First 1
    if (-not $c) { $g = Get-Command ISCC.exe -ErrorAction SilentlyContinue; if ($g) { $c = $g.Source } }
    $c
}

function Find-Dotnet {
    $g = Get-Command dotnet.exe -ErrorAction SilentlyContinue
    if ($g) { return $g.Source }
    $p = Join-Path $env:ProgramFiles 'dotnet\dotnet.exe'
    if (Test-Path -LiteralPath $p) { return $p }
    $null
}

# =============================================================================================== 1. CP
$dllPath = Join-Path $Root 'cp\bin\x64\Release\NoHelloCP.dll'
if (-not $SkipCp) {
    Write-Step 'Building credential provider (cp\build.cmd ship)'
    Invoke-Native (Join-Path $Root 'cp\build.cmd') @('ship')
}
if (-not (Test-Path -LiteralPath $dllPath)) { throw "NoHelloCP.dll not found at $dllPath" }

# =============================================================================================== 2. App
if ($AppDir) {
    $AppDir = (Resolve-Path -LiteralPath $AppDir).ProviderPath
    Write-Step "Using prebuilt app from $AppDir"
}
else {
    Write-Step 'Building app (dotnet build -c Release)'
    $proj = Get-ChildItem -LiteralPath (Join-Path $Root 'app') -Filter '*.csproj' -File -ErrorAction SilentlyContinue | Select-Object -First 1
    if (-not $proj) { throw "No app\*.csproj found. Build the app first or pass -AppDir <folder with NoHello.exe>." }
    $dotnet = Find-Dotnet
    if (-not $dotnet) { throw '.NET SDK (dotnet.exe) not found. Install the .NET SDK or pass -AppDir.' }
    $env:DOTNET_CLI_TELEMETRY_OPTOUT = '1'; $env:DOTNET_NOLOGO = '1'
    # Restore from nuget.org explicitly: a fresh SDK can have an empty user NuGet.Config (no sources at all).
    Invoke-Native $dotnet @('restore', $proj.FullName, '--source', 'https://api.nuget.org/v3/index.json', '-nologo', '-v', 'minimal')
    Invoke-Native $dotnet @('build', $proj.FullName, '-c', 'Release', '--no-restore', '-nologo', '-v', 'minimal')
    $exe = Get-ChildItem -LiteralPath (Join-Path $proj.DirectoryName 'bin\Release') -Recurse -Filter 'NoHello.exe' -File -ErrorAction SilentlyContinue |
        Sort-Object LastWriteTime -Descending | Select-Object -First 1
    if (-not $exe) { throw "dotnet build succeeded but no NoHello.exe under $($proj.DirectoryName)\bin\Release" }
    $AppDir = $exe.DirectoryName
}
if (-not (Test-Path -LiteralPath (Join-Path $AppDir 'NoHello.exe'))) { throw "NoHello.exe not found in $AppDir" }

# =============================================================================================== 3. payload
Write-Step "Staging $Payload"
if (Test-Path -LiteralPath $Payload) { Remove-Item -LiteralPath $Payload -Recurse -Force }
New-Item -ItemType Directory -Path $Payload -Force | Out-Null

Write-Step "Python $PythonVersion runtime (nuget.org, SHA512 + Authenticode)"
$rt = Get-PythonRuntime $PythonVersion
$py = Join-Path $Payload 'python'
Copy-Tree $rt $py
$pyExe = Join-Path $py 'python.exe'

Write-Step 'Installing engine requirements into the runtime (wheels only)'
$pipCache = Join-Path $Cache 'pip'
Invoke-Native $pyExe @('-I', '-m', 'ensurepip', '--default-pip')
$pipArgs = @('-I', '-m', 'pip', 'install', '--isolated', '--disable-pip-version-check', '--no-warn-script-location',
             '--only-binary', ':all:', '--index-url', 'https://pypi.org/simple', '--cache-dir', $pipCache,
             '-r', (Join-Path $Root 'engine\requirements.txt'))
Invoke-Native $pyExe $pipArgs
# (no double quotes in -c code: Windows PowerShell 5.1 mangles embedded quotes in native arguments)
Invoke-Native $pyExe @('-I', '-c', "import cv2, numpy; print('    cv2', cv2.__version__, 'numpy', numpy.__version__); assert hasattr(cv2, 'FaceDetectorYN') and hasattr(cv2, 'FaceRecognizerSF')")
# pip is not needed at runtime: remove it (and its launcher scripts) to keep the shipped runtime minimal.
Invoke-Native $pyExe @('-I', '-m', 'pip', 'uninstall', '--isolated', '-y', '-q', 'pip')
Remove-Item -LiteralPath (Join-Path $py 'Scripts\pip*.exe') -Force -ErrorAction SilentlyContinue

Write-Step 'Models (engine\models.json, SHA256-pinned)'
$modelsDst = Join-Path $Payload 'models'
New-Item -ItemType Directory -Path $modelsDst -Force | Out-Null
foreach ($m in Get-Models) { Copy-Item -LiteralPath $m -Destination $modelsDst -Force }

Write-Step 'Engine, backend, CP, app, docs'
$engDst = Join-Path $Payload 'engine'
New-Item -ItemType Directory -Path $engDst -Force | Out-Null
foreach ($f in 'nohello_engine.py', 'models.json') { Copy-Item -LiteralPath (Join-Path $Root "engine\$f") -Destination $engDst }
New-Item -ItemType Directory -Path (Join-Path $Payload 'backend') -Force | Out-Null
Copy-Item -LiteralPath (Join-Path $Root 'backend\NoHello.Backend.ps1') -Destination (Join-Path $Payload 'backend')
Copy-Item -LiteralPath $dllPath -Destination $Payload
Copy-Tree $AppDir $Payload -ExcludeFiles @('*.pdb', '*.vshost.*') -ExcludeDirs @('app.publish')
Copy-Item -LiteralPath (Join-Path $Root 'VERSION') -Destination $Payload
Copy-Item -LiteralPath (Join-Path $Root 'LICENSE') -Destination (Join-Path $Payload 'LICENSE.txt')
$rec = Join-Path $Root 'docs\RECOVERY.md'
if (Test-Path -LiteralPath $rec) { Copy-Item -LiteralPath $rec -Destination (Join-Path $Payload 'RECOVERY.md') }

# Payload sanity: the runtime must load the engine module's imports in isolated mode.
Invoke-Native $pyExe @('-I', '-B', '-c', 'import sys, cv2, numpy; assert sys.flags.isolated')
$size = [Math]::Round(((Get-ChildItem -LiteralPath $Payload -Recurse -File | Measure-Object Length -Sum).Sum / 1MB), 1)
Write-Host "    payload: $size MB"

if ($SkipInstaller) { Write-Host "`nPayload staged at $Payload (installer skipped)." -ForegroundColor Green; return }

# =============================================================================================== 4. installer
Write-Step 'Wizard images'
$wizDir = Join-Path $Cache 'wizard'
& (Join-Path $PSScriptRoot 'New-WizardImages.ps1') -OutDir $wizDir

Write-Step "Compiling installer (Inno Setup)"
$iscc = Find-Iscc
if (-not $iscc) { throw 'Inno Setup 6 (ISCC.exe) not found. Install it: winget install JRSoftware.InnoSetup' }
$iss = Join-Path $Root 'installer\NoHello.iss'
Invoke-Native $iscc @('/Q', "/DAppVersion=$Version", "/DPayloadDir=$Payload", "/DWizardDir=$wizDir", "/O$Dist", $iss)
$setup = Join-Path $Dist "NoHello-Setup-$Version.exe"
if (-not (Test-Path -LiteralPath $setup)) { throw "ISCC finished but $setup is missing" }
$h = (Get-FileHash -LiteralPath $setup -Algorithm SHA256).Hash
Set-Content -LiteralPath "$setup.sha256" -Value "$h  NoHello-Setup-$Version.exe" -Encoding Ascii
Write-Host ("`nBuilt {0} ({1:N1} MB)`nSHA256 {2}" -f $setup, ((Get-Item -LiteralPath $setup).Length / 1MB), $h) -ForegroundColor Green
