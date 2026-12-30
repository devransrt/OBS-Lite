param(
    [string]$OutPath = "resources\app.ico"
)

Add-Type -AssemblyName System.Drawing

function New-ObsLitePngBytes {
    param([int]$Size)
    $bmp = New-Object System.Drawing.Bitmap($Size, $Size, [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::AntiAlias
    $g.Clear([System.Drawing.Color]::Transparent)

    $pad = [Math]::Max(1.0, $Size * 0.06)
    $diam = $Size - ($pad * 2)

    # Outer dark slate ring (Yami #284CB8 accent edge + #1D1F26 body)
    $outerBrush = New-Object System.Drawing.SolidBrush([System.Drawing.Color]::FromArgb(255, 29, 31, 38))
    $g.FillEllipse($outerBrush, [float]$pad, [float]$pad, [float]$diam, [float]$diam)

    $ringPenWidth = [Math]::Max(1.5, $Size * 0.08)
    $ringPen = New-Object System.Drawing.Pen([System.Drawing.Color]::FromArgb(255, 40, 76, 184), [float]$ringPenWidth)
    $ringInset = $pad + ($ringPenWidth * 0.5)
    $ringDiam = $Size - ($ringInset * 2)
    $g.DrawEllipse($ringPen, [float]$ringInset, [float]$ringInset, [float]$ringDiam, [float]$ringDiam)

    # Inner aperture circles (clean flat OBS silhouette)
    $bladeColor = [System.Drawing.Color]::FromArgb(255, 225, 225, 225)
    $bladeBrush = New-Object System.Drawing.SolidBrush($bladeColor)
    $cx = $Size * 0.5
    $cy = $Size * 0.5
    $subR = $Size * 0.165
    $orbit = $Size * 0.205

    foreach ($deg in @(-90, 30, 150)) {
        $rad = $deg * [Math]::PI / 180.0
        $bx = $cx + [Math]::Cos($rad) * $orbit - $subR
        $by = $cy + [Math]::Sin($rad) * $orbit - $subR
        $g.FillEllipse($bladeBrush, [float]$bx, [float]$by, [float]($subR * 2), [float]($subR * 2))
    }

    # Center subtle Yami cut + crimson dot in center for recording cue
    $centerCutBrush = New-Object System.Drawing.SolidBrush([System.Drawing.Color]::FromArgb(255, 29, 31, 38))
    $cutR = $Size * 0.115
    $g.FillEllipse($centerCutBrush, [float]($cx - $cutR), [float]($cy - $cutR), [float]($cutR * 2), [float]($cutR * 2))

    $recDotBrush = New-Object System.Drawing.SolidBrush([System.Drawing.Color]::FromArgb(255, 227, 59, 87))
    $dotR = $Size * 0.065
    $g.FillEllipse($recDotBrush, [float]($cx - $dotR), [float]($cy - $dotR), [float]($dotR * 2), [float]($dotR * 2))

    $ms = New-Object System.IO.MemoryStream
    $bmp.Save($ms, [System.Drawing.Imaging.ImageFormat]::Png)
    $bytes = $ms.ToArray()

    $ms.Dispose()
    $recDotBrush.Dispose()
    $centerCutBrush.Dispose()
    $bladeBrush.Dispose()
    $ringPen.Dispose()
    $outerBrush.Dispose()
    $g.Dispose()
    $bmp.Dispose()
    return ,$bytes
}

$sizes = @(16, 32, 48, 256)
$frames = @()
foreach ($s in $sizes) {
    $frames += ,@($s, (New-ObsLitePngBytes -Size $s))
}

$outFull = [System.IO.Path]::GetFullPath($OutPath)
$fs = New-Object System.IO.FileStream($outFull, [System.IO.FileMode]::Create)
$bw = New-Object System.IO.BinaryWriter($fs)

# ICONDIR header: Reserved(2)=0, Type(2)=1, Count(2)
$bw.Write([uint16]0)
$bw.Write([uint16]1)
$bw.Write([uint16]$frames.Count)

$offset = 6 + (16 * $frames.Count)
foreach ($f in $frames) {
    $s = [int]$f[0]
    $data = [byte[]]$f[1]
    $wh = if ($s -ge 256) { [byte]0 } else { [byte]$s }
    $bw.Write($wh)             # Width
    $bw.Write($wh)             # Height
    $bw.Write([byte]0)         # ColorCount
    $bw.Write([byte]0)         # Reserved
    $bw.Write([uint16]1)       # Planes
    $bw.Write([uint16]32)      # BitCount
    $bw.Write([uint32]$data.Length)
    $bw.Write([uint32]$offset)
    $offset += $data.Length
}

foreach ($f in $frames) {
    $bw.Write([byte[]]$f[1])
}

$bw.Flush()
$bw.Dispose()
$fs.Dispose()
Write-Output "Generated icon: $outFull"
