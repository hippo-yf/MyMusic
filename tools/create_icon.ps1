# Regenerate all application icon sizes with Windows PowerShell and System.Drawing.
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
$root = Split-Path -Parent $PSScriptRoot
$art = Join-Path $root 'artwork'
[void][System.IO.Directory]::CreateDirectory($art)
$sizes = @(16,20,24,32,40,48,64,96,128,256)

function New-MyMusicIconFrame([int]$size) {
    $large = [Drawing.Bitmap]::new(1024,1024)
    $small = [Drawing.Bitmap]::new($size,$size)
    $painter = [Drawing.Graphics]::FromImage($large)
    $output = [Drawing.Graphics]::FromImage($small)
    $path = [Drawing.Drawing2D.GraphicsPath]::new()
    $brush = [Drawing.Drawing2D.LinearGradientBrush]::new(
        [Drawing.Point]::new(46,-26),[Drawing.Point]::new(210,282),
        [Drawing.Color]::FromArgb(255,169,51),[Drawing.Color]::FromArgb(230,54,31))
    $bytes = [IO.MemoryStream]::new()
    try {
        $painter.SmoothingMode = 'AntiAlias'
        $painter.ScaleTransform(4,4)
        $path.AddArc(4,4,132,132,180,90)
        $path.AddArc(120,4,132,132,270,90)
        $path.AddArc(120,120,132,132,0,90)
        $path.AddArc(4,120,132,132,90,90)
        $path.CloseFigure()
        $painter.FillPath($brush,$path)
        $pen = [Drawing.Pen]::new([Drawing.Color]::White,24)
        try {
            $pen.StartCap = $pen.EndCap = 'Round'
            $heights = @(20,48,76,52,24)
            for ($i = 0; $i -lt 5; ++$i) {
                $x = 52 + 38*$i
                $painter.DrawLine($pen,$x,(128-$heights[$i]),$x,(128+$heights[$i]))
            }
        } finally { $pen.Dispose() }
        $output.InterpolationMode = 'HighQualityBicubic'
        $output.PixelOffsetMode = 'Half'
        $output.DrawImage($large,0,0,$size,$size)
        $small.Save($bytes,[Drawing.Imaging.ImageFormat]::Png)
        return ,$bytes.ToArray()
    } finally {
        foreach ($item in @($bytes,$brush,$path,$output,$painter,$small,$large)) { $item.Dispose() }
    }
}

$frames = foreach ($size in $sizes) { New-MyMusicIconFrame $size }
$stream = [IO.MemoryStream]::new()
$writer = [IO.BinaryWriter]::new($stream)
try {
    $writer.Write([uint16]0)
    $writer.Write([uint16]1)
    $writer.Write([uint16]$sizes.Count)
    $offset = 6 + 16*$sizes.Count
    for ($i=0; $i -lt $sizes.Count; ++$i) {
        $writer.Write([byte]($sizes[$i] % 256))
        $writer.Write([byte]($sizes[$i] % 256))
        $writer.Write([uint16]0)
        $writer.Write([uint16]1)
        $writer.Write([uint16]32)
        $writer.Write([uint32]$frames[$i].Length)
        $writer.Write([uint32]$offset)
        $offset += $frames[$i].Length
    }
    foreach ($frame in $frames) { $writer.Write([byte[]]$frame) }
    $writer.Flush()
    [IO.File]::WriteAllBytes((Join-Path $root 'src\MyMusic.ico'),$stream.ToArray())
    [IO.File]::WriteAllBytes((Join-Path $art 'mymusic.png'),$frames[-1])
} finally { $writer.Dispose(); $stream.Dispose() }
