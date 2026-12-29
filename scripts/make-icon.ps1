param([string]$Out = "")

# Generates resources\LightExplorer.ico (PNG-compressed ICO entries, 16..256 px).
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
$Root = Split-Path -Parent $PSScriptRoot
if (-not $Out) { $Out = Join-Path $Root 'resources\LightExplorer.ico' }

function New-IconPng([int]$size) {
    $bmp = New-Object System.Drawing.Bitmap($size, $size, [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::AntiAlias
    $g.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
    $g.Clear([System.Drawing.Color]::Transparent)
    $s = [single]$size / 256.0

    # Rounded blue tile with a subtle vertical gradient.
    $pad = [single](10 * $s)
    $r = [single](52 * $s)
    $tile = New-Object System.Drawing.Drawing2D.GraphicsPath
    $d = 2 * $r
    $x = $pad; $y = $pad; $w = [single]($size - 2 * $pad); $h = $w
    $tile.AddArc($x, $y, $d, $d, 180, 90)
    $tile.AddArc([single]($x + $w - $d), $y, $d, $d, 270, 90)
    $tile.AddArc([single]($x + $w - $d), [single]($y + $h - $d), $d, $d, 0, 90)
    $tile.AddArc($x, [single]($y + $h - $d), $d, $d, 90, 90)
    $tile.CloseFigure()
    $rect = New-Object System.Drawing.RectangleF($x, $y, $w, $h)
    $grad = New-Object System.Drawing.Drawing2D.LinearGradientBrush($rect,
        [System.Drawing.Color]::FromArgb(255, 56, 148, 235),
        [System.Drawing.Color]::FromArgb(255, 10, 92, 184), 90.0)
    $g.FillPath($grad, $tile)

    # White folder with tab.
    $white = New-Object System.Drawing.SolidBrush([System.Drawing.Color]::FromArgb(255, 255, 255, 255))
    $tab = New-Object System.Drawing.RectangleF([single](58 * $s), [single](82 * $s), [single](74 * $s), [single](34 * $s))
    $body = New-Object System.Drawing.RectangleF([single](58 * $s), [single](104 * $s), [single](140 * $s), [single](88 * $s))
    $g.FillRectangle($white, $body)
    $r2 = [single](16 * $s)
    $tabPath = New-Object System.Drawing.Drawing2D.GraphicsPath
    $tabPath.AddArc($tab.X, $tab.Y, $r2, $r2, 180, 90)
    $tabPath.AddArc([single]($tab.Right - $r2), $tab.Y, $r2, $r2, 270, 90)
    $tabPath.AddLine([single]$tab.Right, [single]$tab.Bottom, [single]$tab.X, [single]$tab.Bottom)
    $tabPath.CloseFigure()
    $g.FillPath($white, $tabPath)
    $bodyPath = New-Object System.Drawing.Drawing2D.GraphicsPath
    $r3 = [single](14 * $s)
    $bodyPath.AddArc($body.X, $body.Y, $r3, $r3, 180, 90)
    $bodyPath.AddArc([single]($body.Right - $r3), $body.Y, $r3, $r3, 270, 90)
    $bodyPath.AddArc([single]($body.Right - $r3), [single]($body.Bottom - $r3), $r3, $r3, 0, 90)
    $bodyPath.AddArc($body.X, [single]($body.Bottom - $r3), $r3, $r3, 90, 90)
    $bodyPath.CloseFigure()
    $g.FillPath($white, $bodyPath)
    # Blue accent stripe on the folder front.
    $stripe = New-Object System.Drawing.SolidBrush([System.Drawing.Color]::FromArgb(255, 10, 92, 184))
    $g.FillRectangle($stripe, [single](58 * $s), [single](156 * $s), [single](140 * $s), [single](10 * $s))
    $g.FillRectangle($white, [single](74 * $s), [single](174 * $s), [single](108 * $s), [single](18 * $s))

    $g.Dispose()
    $ms = New-Object System.IO.MemoryStream
    $bmp.Save($ms, [System.Drawing.Imaging.ImageFormat]::Png)
    $bytes = $ms.ToArray()
    $bmp.Dispose(); $ms.Dispose()
    return ,$bytes
}

$sizes = @(16, 24, 32, 48, 64, 128, 256)
$images = @()
foreach ($sz in $sizes) { $images += ,(New-IconPng $sz) }

$fs = [System.IO.File]::Create($Out)
$bw = New-Object System.IO.BinaryWriter($fs)
$bw.Write([uint16]0); $bw.Write([uint16]1); $bw.Write([uint16]$sizes.Count)
$offset = 6 + 16 * $sizes.Count
for ($i = 0; $i -lt $sizes.Count; $i++) {
    $sz = $sizes[$i]
    $data = $images[$i]
    $dim = if ($sz -ge 256) { 0 } else { $sz }
    $bw.Write([byte]$dim); $bw.Write([byte]$dim); $bw.Write([byte]0); $bw.Write([byte]0)
    $bw.Write([uint16]1); $bw.Write([uint16]32)
    $bw.Write([uint32]$data.Length); $bw.Write([uint32]$offset)
    $offset += $data.Length
}
foreach ($data in $images) { $bw.Write($data) }
$bw.Close(); $fs.Close()
Write-Output "icon written: $Out ($((Get-Item $Out).Length) bytes)"
