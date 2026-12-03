# Draws Raven Claw's icon at every size Windows uses and writes res\fireteam.ico
# (PNG-compressed entries): three claw slashes cutting through a tilted ring, on a
# dark rounded square. The ring is a plain geometric one, not any game's logo.
# usage: powershell -File tools\make_icon.ps1 [-Preview <png>] [-NoRing]
param([string]$Preview = "", [switch]$NoRing)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
Add-Type -ReferencedAssemblies System.Drawing -TypeDefinition @'
using System;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Drawing.Imaging;
using System.IO;

public static class RavenIcon {
    // A slash: a tapered stroke along a quadratic curve, in 0..1 units.
    static PointF[] Slash(float s, float x0, float y0, float cx, float cy, float x1, float y1, float width) {
        const int N = 48;
        var left = new PointF[N + 1];
        var right = new PointF[N + 1];
        for (int i = 0; i <= N; i++) {
            float t = (float)i / N, u = 1 - t;
            float px = u * u * x0 + 2 * u * t * cx + t * t * x1;
            float py = u * u * y0 + 2 * u * t * cy + t * t * y1;
            float dx = 2 * u * (cx - x0) + 2 * t * (x1 - cx);
            float dy = 2 * u * (cy - y0) + 2 * t * (y1 - cy);
            float len = (float)Math.Sqrt(dx * dx + dy * dy);
            float nx = -dy / len, ny = dx / len;
            // thickest a little after the start, tapering to fine points at both ends
            float w = width * (float)Math.Pow(Math.Sin(Math.PI * Math.Pow(t, 0.75)), 1.15) / 2;
            left[i] = new PointF((px + nx * w) * s, (py + ny * w) * s);
            right[N - i] = new PointF((px - nx * w) * s, (py - ny * w) * s);
        }
        var all = new PointF[2 * N + 2];
        left.CopyTo(all, 0);
        right.CopyTo(all, N + 1);
        return all;
    }

    public static byte[] Render(int size, bool ring) {
        using (var bmp = new Bitmap(size, size, PixelFormat.Format32bppArgb))
        using (var g = Graphics.FromImage(bmp)) {
            g.SmoothingMode = SmoothingMode.AntiAlias;
            g.PixelOffsetMode = PixelOffsetMode.HighQuality;
            g.Clear(Color.Transparent);
            float s = size;
            // background: rounded square, dark slate, lighter at the top
            float m = size >= 32 ? s * 0.03f : 0, r = s * 0.22f, bw = s - 2 * m;
            using (var path = new GraphicsPath()) {
                path.AddArc(m, m, 2 * r, 2 * r, 180, 90);
                path.AddArc(m + bw - 2 * r, m, 2 * r, 2 * r, 270, 90);
                path.AddArc(m + bw - 2 * r, m + bw - 2 * r, 2 * r, 2 * r, 0, 90);
                path.AddArc(m, m + bw - 2 * r, 2 * r, 2 * r, 90, 90);
                path.CloseFigure();
                using (var bg = new LinearGradientBrush(new PointF(0, m), new PointF(0, m + bw),
                                                         Color.FromArgb(255, 38, 48, 64), Color.FromArgb(255, 12, 16, 23)))
                    g.FillPath(bg, path);
                if (size >= 24)
                    using (var pen = new Pen(Color.FromArgb(255, 58, 72, 94), Math.Max(1f, s / 64f)))
                        g.DrawPath(pen, path);
            }
            // a tilted ring (an ellipse band), lighter at the top
            if (ring) {
                var saved = g.Save();
                g.TranslateTransform(0.5f * s, 0.52f * s);
                g.RotateTransform(-18);
                float rw = 0.82f * s, rh = 0.34f * s, band = Math.Max(0.085f * s, 1.7f);
                using (var rb = new LinearGradientBrush(new PointF(0, -rh / 2 - band), new PointF(0, rh / 2 + band),
                                                         Color.FromArgb(255, 214, 226, 240), Color.FromArgb(255, 92, 114, 142)))
                using (var pen = new Pen(rb, band))
                    g.DrawEllipse(pen, -rw / 2, -rh / 2, rw, rh);
                g.Restore(saved);
            }
            // three slashes, top right to bottom left; thicker at small sizes so they stay visible
            float wide = Math.Max(0.064f, 1.8f / s);
            float[] off = { -0.16f, 0f, 0.16f };
            float[] len = { 0.86f, 1f, 0.86f };
            using (var fill = new LinearGradientBrush(new PointF(0.78f * s, 0.14f * s), new PointF(0.22f * s, 0.86f * s),
                                                       Color.FromArgb(255, 255, 176, 92), Color.FromArgb(255, 228, 52, 40))) {
                for (int i = 0; i < 3; i++) {
                    float o = off[i], k = len[i];
                    // centre line of the middle slash, shifted sideways (perpendicular-ish) for the others
                    float x0 = 0.70f + o * 0.78f, y0 = 0.17f + o * 0.62f;
                    float x1 = 0.24f + o * 0.78f, y1 = 0.83f + o * 0.62f;
                    float mx = (x0 + x1) / 2, my = (y0 + y1) / 2;
                    x0 = mx + (x0 - mx) * k; y0 = my + (y0 - my) * k;
                    x1 = mx + (x1 - mx) * k; y1 = my + (y1 - my) * k;
                    float cx = mx + 0.06f, cy = my + 0.04f;  // a slight curve
                    var poly = Slash(s, x0, y0, cx, cy, x1, y1, wide);
                    // a dark edge where a slash crosses the ring, so it reads as cut through it
                    if (ring && size >= 24)  // (at the smallest sizes the edge just muddies the slashes)
                        using (var edge = new Pen(Color.FromArgb(255, 14, 18, 26), Math.Max(0.024f * s, 0.8f)) { LineJoin = LineJoin.Round })
                            g.DrawPolygon(edge, poly);
                    g.FillPolygon(fill, poly);
                }
            }
            using (var ms = new MemoryStream()) {
                bmp.Save(ms, ImageFormat.Png);
                return ms.ToArray();
            }
        }
    }
}
'@

$sizes = 16, 20, 24, 32, 40, 48, 64, 128, 256
$images = foreach ($n in $sizes) { , [RavenIcon]::Render($n, -not $NoRing) }

# ICO: header, one directory entry per size, then the PNG data
$out = New-Object IO.MemoryStream
$w = New-Object IO.BinaryWriter($out)
$w.Write([uint16]0); $w.Write([uint16]1); $w.Write([uint16]$sizes.Count)
$offset = 6 + 16 * $sizes.Count
for ($i = 0; $i -lt $sizes.Count; $i++) {
    $n = $sizes[$i]
    $w.Write([byte]($n % 256)); $w.Write([byte]($n % 256))  # 256 is written as 0
    $w.Write([byte]0); $w.Write([byte]0)
    $w.Write([uint16]1); $w.Write([uint16]32)
    $w.Write([uint32]$images[$i].Length); $w.Write([uint32]$offset)
    $offset += $images[$i].Length
}
foreach ($img in $images) { $w.Write($img) }
$w.Flush()
$res = Join-Path (Split-Path $PSScriptRoot) 'res'
New-Item -ItemType Directory -Force $res | Out-Null
[IO.File]::WriteAllBytes((Join-Path $res 'fireteam.ico'), $out.ToArray())
"wrote $(Join-Path $res 'fireteam.ico') ($($sizes -join ', ') px)"

if ($Preview) {
    # every size side by side, on a light and a dark strip
    [int]$W = ($sizes | Measure-Object -Sum).Sum + 16 * ($sizes.Count + 1)
    [int]$H = 2 * (256 + 32)
    $sheet = New-Object Drawing.Bitmap -ArgumentList $W, $H
    $g = [Drawing.Graphics]::FromImage($sheet)
    $g.Clear([Drawing.Color]::FromArgb(240, 240, 240))
    $g.FillRectangle((New-Object Drawing.SolidBrush([Drawing.Color]::FromArgb(32, 32, 32))), 0, 256 + 32, $W, 256 + 32)
    $x = 16
    for ($i = 0; $i -lt $sizes.Count; $i++) {
        $img = [Drawing.Image]::FromStream((New-Object IO.MemoryStream(, $images[$i])))
        $g.DrawImageUnscaled($img, $x, 16 + 256 - $sizes[$i])
        $g.DrawImageUnscaled($img, $x, 256 + 48 + 256 - $sizes[$i])
        $x += $sizes[$i] + 16
    }
    $sheet.Save($Preview, [Drawing.Imaging.ImageFormat]::Png)
    "preview: $Preview"
}
