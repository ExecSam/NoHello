#Requires -Version 5.1
<#
.SYNOPSIS
    Generates the Inno Setup wizard bitmaps from docs\assets\readme\logo.png (black background, neon mark).
      wizard-<scale>.bmp        large side image (164x314 @100%) - face mark + wordmark
      wizard-small-<scale>.bmp  small header image (55x55 @100%)  - face mark only
    Scales 100/150/200 % so the modern wizard stays sharp on high-DPI screens. Output: 24-bit BMP.
#>
[CmdletBinding()]
param(
    [string]$Logo,
    [string]$OutDir
)
Set-StrictMode -Version 2.0
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
if (-not $Logo) { $Logo = Join-Path (Split-Path -Parent $here) 'docs\assets\readme\logo.png' }
if (-not $OutDir) { $OutDir = Join-Path $here 'cache\wizard' }

if (-not (Test-Path -LiteralPath $Logo)) { throw "Logo not found: $Logo" }
New-Item -ItemType Directory -Path $OutDir -Force | Out-Null
$src = [Drawing.Image]::FromFile([IO.Path]::GetFullPath($Logo))
try {
    # Regions of the 1672x941 logo, as fractions so a re-exported logo of another size still works.
    $W = $src.Width; $H = $src.Height
    $mark = New-Object Drawing.RectangleF ([float]($W * 0.315)), ([float]($H * 0.070)), ([float]($W * 0.370)), ([float]($H * 0.535))
    $word = New-Object Drawing.RectangleF ([float]($W * 0.225)), ([float]($H * 0.600)), ([float]($W * 0.550)), ([float]($H * 0.240))

    function New-Bmp([int]$w, [int]$h, [scriptblock]$Paint, [string]$Path) {
        $bmp = New-Object Drawing.Bitmap $w, $h, ([Drawing.Imaging.PixelFormat]::Format24bppRgb)
        $g = [Drawing.Graphics]::FromImage($bmp)
        try {
            $g.InterpolationMode = [Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
            $g.SmoothingMode = [Drawing.Drawing2D.SmoothingMode]::HighQuality
            $g.PixelOffsetMode = [Drawing.Drawing2D.PixelOffsetMode]::HighQuality
            $g.Clear([Drawing.Color]::Black)
            & $Paint $g $w $h
            $bmp.Save($Path, [Drawing.Imaging.ImageFormat]::Bmp)
        }
        finally { $g.Dispose(); $bmp.Dispose() }
    }

    function Draw-Fit($g, [Drawing.RectangleF]$from, [float]$cx, [float]$top, [float]$maxW, [float]$maxH) {
        $s = [Math]::Min($maxW / $from.Width, $maxH / $from.Height)
        $dw = $from.Width * $s; $dh = $from.Height * $s
        $dst = New-Object Drawing.RectangleF ([float]($cx - $dw / 2)), $top, ([float]$dw), ([float]$dh)
        $g.DrawImage($src, $dst, $from, [Drawing.GraphicsUnit]::Pixel)
        $dh
    }

    $files = @()
    foreach ($scale in 100, 150, 200) {
        $f = $scale / 100.0
        $lw = [int][Math]::Round(164 * $f); $lh = [int][Math]::Round(314 * $f)
        $large = Join-Path $OutDir "wizard-$scale.bmp"
        New-Bmp $lw $lh {
            param($g, $w, $h)
            $markH = Draw-Fit $g $mark ($w / 2) ([float]($h * 0.22)) ([float]($w * 0.80)) ([float]($h * 0.40))
            [void](Draw-Fit $g $word ($w / 2) ([float]($h * 0.22 + $markH + $h * 0.05)) ([float]($w * 0.88)) ([float]($h * 0.16)))
        } $large
        $sw = [int][Math]::Round(55 * $f)
        $small = Join-Path $OutDir "wizard-small-$scale.bmp"
        New-Bmp $sw $sw {
            param($g, $w, $h)
            $m = [float]($w * 0.06)
            [void](Draw-Fit $g $mark ($w / 2) $m ([float]($w - 2 * $m)) ([float]($h - 2 * $m)))
        } $small
        $files += $large, $small
    }
}
finally { $src.Dispose() }
$files | ForEach-Object { Write-Host "  wrote $_" }
