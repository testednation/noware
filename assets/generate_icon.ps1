Add-Type -AssemblyName System.Drawing
$ErrorActionPreference = 'Stop'
$assetsDir = 'C:\Users\Administrator\Documents\NoWare\assets'
New-Item -ItemType Directory -Force -Path $assetsDir | Out-Null

function Pt([float]$x, [float]$y) {
    return [System.Drawing.PointF]::new($x, $y)
}

function New-NoWareBitmap([int]$sz) {
    $bmp = [System.Drawing.Bitmap]::new($sz, $sz, [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::AntiAlias
    $g.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
    $g.PixelOffsetMode = [System.Drawing.Drawing2D.PixelOffsetMode]::HighQuality
    $g.Clear([System.Drawing.Color]::Transparent)

    [float]$s = [float]$sz / 256.0
    [float]$pad = 12.0 * $s
    [float]$rad = 48.0 * $s
    [float]$d = $rad * 2.0
    $rect = [System.Drawing.RectangleF]::new($pad, $pad, ($sz - 2.0 * $pad), ($sz - 2.0 * $pad))

    $path = [System.Drawing.Drawing2D.GraphicsPath]::new()
    $path.AddArc($rect.X, $rect.Y, $d, $d, 180, 90)
    $path.AddArc($rect.Right - $d, $rect.Y, $d, $d, 270, 90)
    $path.AddArc($rect.Right - $d, $rect.Bottom - $d, $d, $d, 0, 90)
    $path.AddArc($rect.X, $rect.Bottom - $d, $d, $d, 90, 90)
    $path.CloseFigure()

    # Deep obsidian-navy gradient tile
    $bgBrush = [System.Drawing.Drawing2D.LinearGradientBrush]::new(
        (Pt 0 0), (Pt $sz $sz),
        [System.Drawing.Color]::FromArgb(255, 13, 21, 38),
        [System.Drawing.Color]::FromArgb(255, 34, 24, 78))
    $g.FillPath($bgBrush, $path)

    # Outer cyan-violet luminous border
    $borderBrush = [System.Drawing.Drawing2D.LinearGradientBrush]::new(
        (Pt 0 0), (Pt $sz $sz),
        [System.Drawing.Color]::FromArgb(255, 56, 189, 248),
        [System.Drawing.Color]::FromArgb(255, 168, 85, 247))
    $borderPen = [System.Drawing.Pen]::new($borderBrush, [float][Math]::Max(2.0, 8.0 * $s))
    $g.DrawPath($borderPen, $path)

    # Subtle hypervisor ring plate beneath the N monolith
    $platePen = [System.Drawing.Pen]::new([System.Drawing.Color]::FromArgb(180, 56, 189, 248), [float][Math]::Max(1.5, 5.0 * $s))
    $plateBrush = [System.Drawing.SolidBrush]::new([System.Drawing.Color]::FromArgb(48, 56, 189, 248))
    [System.Drawing.PointF[]]$pBase = @(
        (Pt (128 * $s) (164 * $s)),
        (Pt (212 * $s) (192 * $s)),
        (Pt (128 * $s) (222 * $s)),
        (Pt (44 * $s)  (192 * $s))
    )
    $g.FillPolygon($plateBrush, $pBase)
    $g.DrawPolygon($platePen, $pBase)

    # Geometric 'N' pillars (electric cyan -> indigo)
    $nBrush = [System.Drawing.Drawing2D.LinearGradientBrush]::new(
        (Pt (56 * $s) (48 * $s)), (Pt (200 * $s) (196 * $s)),
        [System.Drawing.Color]::FromArgb(255, 56, 189, 248),
        [System.Drawing.Color]::FromArgb(255, 129, 140, 248))
    $g.FillRectangle($nBrush, [float](60 * $s),  [float](52 * $s), [float](32 * $s), [float](138 * $s))
    $g.FillRectangle($nBrush, [float](164 * $s), [float](52 * $s), [float](32 * $s), [float](138 * $s))

    # Diagonal hypervisor beam (emerald -> cyan)
    $diagBrush = [System.Drawing.Drawing2D.LinearGradientBrush]::new(
        (Pt (60 * $s) (52 * $s)), (Pt (196 * $s) (190 * $s)),
        [System.Drawing.Color]::FromArgb(255, 52, 211, 153),
        [System.Drawing.Color]::FromArgb(255, 56, 189, 248))
    [System.Drawing.PointF[]]$diagPts = @(
        (Pt (60 * $s)  (52 * $s)),
        (Pt (96 * $s)  (52 * $s)),
        (Pt (196 * $s) (190 * $s)),
        (Pt (160 * $s) (190 * $s))
    )
    $g.FillPolygon($diagBrush, $diagPts)

    # Top glowing VT-x spark accent
    $sparkBrush = [System.Drawing.SolidBrush]::new([System.Drawing.Color]::FromArgb(255, 167, 243, 208))
    $g.FillEllipse($sparkBrush, [float](184 * $s), [float](38 * $s), [float](24 * $s), [float](24 * $s))

    $g.Dispose()
    return $bmp
}

function Convert-BmpToIcoDib([System.Drawing.Bitmap]$bmp) {
    $w = $bmp.Width; $h = $bmp.Height
    $ms = [System.IO.MemoryStream]::new()
    $bw = [System.IO.BinaryWriter]::new($ms)
    $bw.Write([int32]40)
    $bw.Write([int32]$w)
    $bw.Write([int32]($h * 2))
    $bw.Write([int16]1)
    $bw.Write([int16]32)
    $bw.Write([int32]0)
    $bw.Write([int32]($w * $h * 4))
    $bw.Write([int32]0); $bw.Write([int32]0); $bw.Write([int32]0); $bw.Write([int32]0)
    for ($y = $h - 1; $y -ge 0; $y--) {
        for ($x = 0; $x -lt $w; $x++) {
            $c = $bmp.GetPixel($x, $y)
            $bw.Write([byte]$c.B); $bw.Write([byte]$c.G); $bw.Write([byte]$c.R); $bw.Write([byte]$c.A)
        }
    }
    $rowBytes = [int]([Math]::Ceiling($w / 32.0) * 4)
    $andMask = New-Object byte[] ($rowBytes * $h)
    for ($y = $h - 1; $y -ge 0; $y--) {
        $dstRow = ($h - 1 - $y) * $rowBytes
        for ($x = 0; $x -lt $w; $x++) {
            if ($bmp.GetPixel($x, $y).A -lt 128) {
                $byteIdx = $dstRow + [int][Math]::Floor($x / 8)
                $andMask[$byteIdx] = $andMask[$byteIdx] -bor (0x80 -shr ($x % 8))
            }
        }
    }
    $bw.Write($andMask)
    $bw.Flush()
    return ,$ms.ToArray()
}

$sizes = @(16, 32, 48, 256)
$frameSizes = [System.Collections.Generic.List[int]]::new()
$frameBytes = [System.Collections.Generic.List[byte[]]]::new()
foreach ($sz in $sizes) {
    $bmp = New-NoWareBitmap $sz
    $frameSizes.Add($sz)
    if ($sz -eq 256) {
        $bmp.Save((Join-Path $assetsDir 'noware_icon.png'), [System.Drawing.Imaging.ImageFormat]::Png)
        $pms = [System.IO.MemoryStream]::new()
        $bmp.Save($pms, [System.Drawing.Imaging.ImageFormat]::Png)
        $frameBytes.Add($pms.ToArray())
    } else {
        $frameBytes.Add((Convert-BmpToIcoDib $bmp))
    }
    $bmp.Dispose()
}

$icoPath = Join-Path $assetsDir 'noware.ico'
$fs = [System.IO.File]::Create($icoPath)
$w = [System.IO.BinaryWriter]::new($fs)
$w.Write([int16]0); $w.Write([int16]1); $w.Write([int16]$frameSizes.Count)
$offset = 6 + 16 * $frameSizes.Count
for ($i = 0; $i -lt $frameSizes.Count; $i++) {
    $sz = $frameSizes[$i]; [byte[]]$data = $frameBytes[$i]
    $b = if ($sz -ge 256) { [byte]0 } else { [byte]$sz }
    $w.Write($b); $w.Write($b); $w.Write([byte]0); $w.Write([byte]0)
    $w.Write([int16]1); $w.Write([int16]32)
    $w.Write([int32]$data.Length); $w.Write([int32]$offset)
    $offset += $data.Length
}
for ($i = 0; $i -lt $frameBytes.Count; $i++) { [byte[]]$data = $frameBytes[$i]; $w.Write($data) }
$w.Close(); $fs.Close()
Get-Item $icoPath, (Join-Path $assetsDir 'noware_icon.png') | Select-Object Name, Length
