# Draws the README banner (docs\images\banner.png, 1280x360): the icon, the name, a one-line
# description and a few feature tags. With -Social <png>, draws GitHub's 1280x640 social preview
# there instead (the same, plus a line saying the project is unofficial).
# Uses the icon drawing code from tools\make_icon.ps1 (without writing the .ico).
# usage: powershell -File tools\make_banner.ps1 [-Social <png>]
param([string]$Social = "")
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
$src = Get-Content -LiteralPath (Join-Path $PSScriptRoot 'make_icon.ps1') -Raw
$a = $src.IndexOf("@'") + 2; $b = $src.IndexOf("'@")
if (-not ("RavenIcon" -as [type])) { Add-Type -ReferencedAssemblies System.Drawing -TypeDefinition $src.Substring($a, $b - $a) }

function Font($name, $px) { New-Object Drawing.Font -ArgumentList $name, $px, ([Drawing.FontStyle]::Regular), ([Drawing.GraphicsUnit]::Pixel) }
function Brush($r, $g, $b) { New-Object Drawing.SolidBrush ([Drawing.Color]::FromArgb($r, $g, $b)) }
function Icon($size) { [Drawing.Image]::FromStream((New-Object IO.MemoryStream(, [RavenIcon]::Render($size, $true)))) }

$isSocial = [bool]$Social
[int]$width = 1280
[int]$height = if ($isSocial) { 640 } else { 360 }
$bmp = New-Object Drawing.Bitmap -ArgumentList $width, $height
$g = [Drawing.Graphics]::FromImage($bmp)
$g.SmoothingMode = 'AntiAlias'; $g.TextRenderingHint = 'AntiAliasGridFit'; $g.InterpolationMode = 'HighQualityBicubic'

# background: dark slate, lighter towards the top left like the icon's, with a faint oversized
# copy of the icon on the right and a thin stripe in the slashes' colours along the bottom
$bg = New-Object Drawing.Drawing2D.LinearGradientBrush -ArgumentList (New-Object Drawing.Point 0, 0), (New-Object Drawing.Point $width, $height), ([Drawing.Color]::FromArgb(30, 38, 52)), ([Drawing.Color]::FromArgb(9, 12, 18))
$g.FillRectangle($bg, 0, 0, $width, $height)
[int]$ghostSize = if ($isSocial) { 900 } else { 640 }
$ghost = Icon $ghostSize
$cm = New-Object Drawing.Imaging.ColorMatrix; $cm.Matrix33 = 0.06
$ia = New-Object Drawing.Imaging.ImageAttributes; $ia.SetColorMatrix($cm)
[int]$ghostY = if ($isSocial) { -150 } else { -140 }
$g.DrawImage($ghost, (New-Object Drawing.Rectangle -ArgumentList ($width - 520), $ghostY, $ghostSize, $ghostSize), 0, 0, $ghostSize, $ghostSize, 'Pixel', $ia)
$stripe = New-Object Drawing.Drawing2D.LinearGradientBrush -ArgumentList (New-Object Drawing.Point 0, 0), (New-Object Drawing.Point $width, 0), ([Drawing.Color]::FromArgb(255, 176, 92)), ([Drawing.Color]::FromArgb(228, 52, 40))
$g.FillRectangle($stripe, 0, $height - 6, $width, 6)

# layout: icon on the left, text block to its right, both centred vertically
[int]$iconSize = if ($isSocial) { 300 } else { 236 }
[int]$x = if ($isSocial) { 448 } else { 360 }
[int]$top = if ($isSocial) { 168 } else { 52 }
$g.DrawImage((Icon $iconSize), ($x - $iconSize - 52), [int](($height - $iconSize) / 2) - 3, $iconSize, $iconSize)

$white = Brush 240 244 250; $soft = Brush 176 190 210; $dim = Brush 120 134 156
[int]$titlePx = if ($isSocial) { 76 } else { 70 }
$g.DrawString("Raven Claw", (Font "Segoe UI Semibold" $titlePx), $white, $x, $top)
$g.DrawString("A native Windows port of the arcade game", (Font "Segoe UI" 30), $soft, $x + 4, $top + $titlePx + 22)
$g.DrawString("Halo: Fireteam Raven (v3.11)", (Font "Segoe UI Semibold" 30), $soft, $x + 4, $top + $titlePx + 60)

$tagFont = Font "Segoe UI" 21
[int]$tagY = $top + $titlePx + 118
$tx = $x + 4
foreach ($t in "Runs natively", "Online co-op", "Any resolution", "Mouse & controller") {
    $sz = $g.MeasureString($t, $tagFont)
    [int]$tagW = $sz.Width + 28; [int]$tagH = 38; $r = 19
    $path = New-Object Drawing.Drawing2D.GraphicsPath
    $path.AddArc($tx, $tagY, 2 * $r, 2 * $r, 90, 180); $path.AddArc($tx + $tagW - 2 * $r, $tagY, 2 * $r, 2 * $r, 270, 180); $path.CloseFigure()
    $g.FillPath((Brush 36 46 62), $path)
    $g.DrawPath((New-Object Drawing.Pen ([Drawing.Color]::FromArgb(70, 86, 110)), 1.5), $path)
    $g.DrawString($t, $tagFont, $soft, $tx + 14, $tagY + ($tagH - $sz.Height) / 2)
    $tx += $tagW + 12
}
if ($isSocial) {
    $g.DrawString("Unofficial fan project. Not affiliated with Microsoft, 343 Industries, Raw Thrills or Play Mechanix.", (Font "Segoe UI" 18), $dim, $x + 4, $tagY + 78)
}

$out = if ($isSocial) { $Social } else { Join-Path (Split-Path $PSScriptRoot) 'docs\images\banner.png' }
New-Item -ItemType Directory -Force (Split-Path $out) | Out-Null
$bmp.Save($out, [Drawing.Imaging.ImageFormat]::Png)
"wrote $out (${width}x$height, $([math]::Round((Get-Item $out).Length / 1KB)) KB)"
