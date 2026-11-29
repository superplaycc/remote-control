[CmdletBinding()]
param(
    [string]$OutputPath = (Join-Path $PSScriptRoot '../winui/Assets/RemoteControl.ico'),
    [string]$PreviewPath = ''
)

$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing

function New-RoundedPath([single]$x, [single]$y, [single]$width, [single]$height, [single]$radius) {
    $path = [System.Drawing.Drawing2D.GraphicsPath]::new()
    $diameter = [single](2 * $radius)
    $path.AddArc($x, $y, $diameter, $diameter, 180, 90)
    $path.AddArc(($x + $width - $diameter), $y, $diameter, $diameter, 270, 90)
    $path.AddArc(($x + $width - $diameter), ($y + $height - $diameter), $diameter, $diameter, 0, 90)
    $path.AddArc($x, ($y + $height - $diameter), $diameter, $diameter, 90, 90)
    $path.CloseFigure()
    return $path
}

function New-IconPng([int]$size, [string]$previewPath) {
    $canvas = 512
    $bitmap = [System.Drawing.Bitmap]::new($canvas, $canvas, [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $graphics = [System.Drawing.Graphics]::FromImage($bitmap)
    $graphics.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::AntiAlias
    $graphics.CompositingQuality = [System.Drawing.Drawing2D.CompositingQuality]::HighQuality
    $graphics.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
    $graphics.PixelOffsetMode = [System.Drawing.Drawing2D.PixelOffsetMode]::HighQuality
    $graphics.Clear([System.Drawing.Color]::Transparent)

    $outer = New-RoundedPath 18 18 476 476 110
    $background = [System.Drawing.Drawing2D.LinearGradientBrush]::new(
        [System.Drawing.Rectangle]::new(18, 18, 476, 476),
        [System.Drawing.Color]::FromArgb(255, 33, 43, 59),
        [System.Drawing.Color]::FromArgb(255, 10, 16, 26),
        315)
    $graphics.FillPath($background, $outer)
    $border = [System.Drawing.Pen]::new([System.Drawing.Color]::FromArgb(230, 217, 176, 100), 8)
    $graphics.DrawPath($border, $outer)

    # Rear display: cool steel edge to suggest the remote machine.
    $rear = New-RoundedPath 83 119 253 199 28
    $rearFill = [System.Drawing.SolidBrush]::new([System.Drawing.Color]::FromArgb(255, 23, 34, 48))
    $rearEdge = [System.Drawing.Pen]::new([System.Drawing.Color]::FromArgb(255, 112, 139, 163), 12)
    $graphics.FillPath($rearFill, $rear)
    $graphics.DrawPath($rearEdge, $rear)
    $rearScreen = New-RoundedPath 101 137 217 163 14
    $screenFill = [System.Drawing.SolidBrush]::new([System.Drawing.Color]::FromArgb(255, 12, 20, 31))
    $graphics.FillPath($screenFill, $rearScreen)
    $rearDot = [System.Drawing.SolidBrush]::new([System.Drawing.Color]::FromArgb(255, 119, 153, 181))
    $graphics.FillEllipse($rearDot, 124, 160, 14, 14)
    $graphics.FillEllipse($rearDot, 150, 160, 14, 14)
    $graphics.FillEllipse($rearDot, 176, 160, 14, 14)

    # Front display: warm accent matching the application's existing gold UI.
    $front = New-RoundedPath 177 202 251 188 30
    $frontFill = [System.Drawing.Drawing2D.LinearGradientBrush]::new(
        [System.Drawing.Rectangle]::new(177, 202, 251, 188),
        [System.Drawing.Color]::FromArgb(255, 37, 39, 43),
        [System.Drawing.Color]::FromArgb(255, 17, 23, 33),
        90)
    $frontEdge = [System.Drawing.Pen]::new([System.Drawing.Color]::FromArgb(255, 231, 190, 102), 13)
    $graphics.FillPath($frontFill, $front)
    $graphics.DrawPath($frontEdge, $front)
    $frontScreen = New-RoundedPath 197 222 211 148 17
    $graphics.FillPath($screenFill, $frontScreen)

    # Connection path and endpoints read clearly at small icon sizes.
    $glowPen = [System.Drawing.Pen]::new([System.Drawing.Color]::FromArgb(50, 246, 199, 108), 34)
    $linePen = [System.Drawing.Pen]::new([System.Drawing.Color]::FromArgb(255, 246, 199, 108), 14)
    $linePen.StartCap = [System.Drawing.Drawing2D.LineCap]::Round
    $linePen.EndCap = [System.Drawing.Drawing2D.LineCap]::Round
    $graphics.DrawLine($glowPen, 244, 296, 352, 296)
    $graphics.DrawLine($linePen, 244, 296, 352, 296)
    $nodeFill = [System.Drawing.SolidBrush]::new([System.Drawing.Color]::FromArgb(255, 255, 225, 165))
    $nodeEdge = [System.Drawing.Pen]::new([System.Drawing.Color]::FromArgb(255, 139, 99, 45), 5)
    foreach ($nodeX in @(230, 340)) {
        $graphics.FillEllipse($nodeFill, $nodeX, 282, 28, 28)
        $graphics.DrawEllipse($nodeEdge, $nodeX, 282, 28, 28)
    }
    $arrow = [System.Drawing.Drawing2D.GraphicsPath]::new()
    $arrow.AddPolygon([System.Drawing.Point[]]@([System.Drawing.Point]::new(343, 268), [System.Drawing.Point]::new(367, 296), [System.Drawing.Point]::new(343, 324)))
    $arrowFill = [System.Drawing.SolidBrush]::new([System.Drawing.Color]::FromArgb(255, 246, 199, 108))
    $graphics.FillPath($arrowFill, $arrow)

    # Compact monitor stand.
    $standPen = [System.Drawing.Pen]::new([System.Drawing.Color]::FromArgb(255, 231, 190, 102), 15)
    $standPen.StartCap = [System.Drawing.Drawing2D.LineCap]::Round
    $standPen.EndCap = [System.Drawing.Drawing2D.LineCap]::Round
    $graphics.DrawLine($standPen, 300, 395, 300, 420)
    $graphics.DrawLine($standPen, 265, 423, 335, 423)

    $scaled = [System.Drawing.Bitmap]::new($size, $size, [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $smallGraphics = [System.Drawing.Graphics]::FromImage($scaled)
    $smallGraphics.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::HighQuality
    $smallGraphics.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
    $smallGraphics.PixelOffsetMode = [System.Drawing.Drawing2D.PixelOffsetMode]::HighQuality
    $smallGraphics.DrawImage($bitmap, [System.Drawing.Rectangle]::new(0, 0, $size, $size))

    if ($previewPath -and $size -eq 256) {
        $previewDirectory = Split-Path -Parent ([IO.Path]::GetFullPath($previewPath))
        $null = New-Item -ItemType Directory -Path $previewDirectory -Force
        $scaled.Save($previewPath, [System.Drawing.Imaging.ImageFormat]::Png)
    }
    $stream = [IO.MemoryStream]::new()
    $scaled.Save($stream, [System.Drawing.Imaging.ImageFormat]::Png)
    $bytes = $stream.ToArray()

    foreach ($resource in @($stream, $smallGraphics, $scaled, $graphics, $bitmap, $outer, $background, $border, $rear, $rearFill, $rearEdge, $rearScreen, $screenFill, $rearDot, $front, $frontFill, $frontEdge, $frontScreen, $glowPen, $linePen, $nodeFill, $nodeEdge, $arrow, $arrowFill, $standPen)) {
        if ($null -ne $resource -and $resource -is [IDisposable]) { $resource.Dispose() }
    }
    return ,$bytes
}

$OutputPath = [IO.Path]::GetFullPath($OutputPath)
$null = New-Item -ItemType Directory -Path (Split-Path -Parent $OutputPath) -Force
$sizes = @(256, 128, 64, 48, 32, 16)
$frames = foreach ($size in $sizes) { New-IconPng $size $PreviewPath }
$stream = [IO.MemoryStream]::new()
$writer = [IO.BinaryWriter]::new($stream)
$writer.Write([UInt16]0)
$writer.Write([UInt16]1)
$writer.Write([UInt16]$frames.Count)
$offset = 6 + (16 * $frames.Count)
for ($i = 0; $i -lt $frames.Count; $i++) {
    $size = $sizes[$i]
    $frame = $frames[$i]
    $dimension = if ($size -eq 256) { [byte]0 } else { [byte]$size }
    $writer.Write($dimension)
    $writer.Write($dimension)
    $writer.Write([byte]0)
    $writer.Write([byte]0)
    $writer.Write([UInt16]1)
    $writer.Write([UInt16]32)
    $writer.Write([UInt32]$frame.Length)
    $writer.Write([UInt32]$offset)
    $offset += $frame.Length
}
foreach ($frame in $frames) { $writer.Write($frame) }
$writer.Flush()
[IO.File]::WriteAllBytes($OutputPath, $stream.ToArray())
$writer.Dispose()
$stream.Dispose()
Get-Item -LiteralPath $OutputPath | Select-Object FullName, Length
