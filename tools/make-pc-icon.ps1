# Build a Windows ICO or an opaque iOS app icon from the Android launcher vectors.
[CmdletBinding()]
param([Parameter(Mandatory)][string]$OutputFile, [switch]$IOS)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName PresentationCore,WindowsBase
$resource = Join-Path (Split-Path $PSScriptRoot -Parent) 'android\app\src\main\res\drawable'
[xml]$foreground = Get-Content -LiteralPath "$resource\ic_launcher_foreground.xml" -Raw -Encoding UTF8
[xml]$background = Get-Content -LiteralPath "$resource\ic_launcher_background.xml" -Raw -Encoding UTF8
$start = [Windows.Media.ColorConverter]::ConvertFromString($background.shape.gradient.startColor)
$end = [Windows.Media.ColorConverter]::ConvertFromString($background.shape.gradient.endColor)
$fill = [Windows.Media.LinearGradientBrush]::new($start, $end, 45.0)
$white = [Windows.Media.Brushes]::White
$sizes = 16,20,24,32,40,48,64,128,256
if ($IOS) { $sizes = @(1024) }
$entries = [Collections.Generic.List[byte[]]]::new()
foreach ($size in $sizes) {
  $visual = [Windows.Media.DrawingVisual]::new()
  $dc = $visual.RenderOpen()
  # Crop the padding used by Android adaptive icons, keeping the signal arcs.
  $dc.PushTransform([Windows.Media.ScaleTransform]::new($size / 72.0, $size / 72.0))
  if ($IOS) {
    # The system applies the rounded mask after installation.
    $dc.DrawRectangle($fill, $null, [Windows.Rect]::new(0, 0, 72, 72))
  } else {
    $dc.DrawRoundedRectangle($fill, $null, [Windows.Rect]::new(0, 0, 72, 72), 15, 15)
  }
  $dc.PushTransform([Windows.Media.TranslateTransform]::new(-18, -17))
  foreach ($shape in $foreground.vector.path) {
    $path = [Windows.Media.Geometry]::Parse($shape.pathData)
    if ($shape.strokeWidth) {
      $pen = [Windows.Media.Pen]::new($white, [double]$shape.strokeWidth)
      $pen.StartLineCap = $pen.EndLineCap = 'Round'
      $dc.DrawGeometry($null, $pen, $path)
    } else {
      $dc.DrawGeometry($white, $null, $path)
    }
  }
  $dc.Pop()
  $dc.Pop()
  $dc.Close()
  $bitmap = [Windows.Media.Imaging.RenderTargetBitmap]::new($size, $size, 96, 96, [Windows.Media.PixelFormats]::Pbgra32)
  $bitmap.Render($visual)
  $encoder = [Windows.Media.Imaging.PngBitmapEncoder]::new()
  if ($IOS) {
    $bitmap = [Windows.Media.Imaging.FormatConvertedBitmap]::new($bitmap, [Windows.Media.PixelFormats]::Bgr24, $null, 0)
  }
  $encoder.Frames.Add([Windows.Media.Imaging.BitmapFrame]::Create($bitmap))
  $stream = [IO.MemoryStream]::new()
  $encoder.Save($stream)
  $entries.Add($stream.ToArray())
  $stream.Dispose()
}
if ($IOS) {
  [IO.File]::WriteAllBytes($OutputFile, $entries[0])
  return
}
$writer = [IO.BinaryWriter]::new([IO.File]::Create($OutputFile))
try {
  $writer.Write([uint16]0)
  $writer.Write([uint16]1)
  $writer.Write([uint16]$entries.Count)
  $offset = 6 + 16 * $entries.Count
  for ($i = 0; $i -lt $entries.Count; $i++) {
    $dimension = [byte]($sizes[$i] % 256)
    $writer.Write([byte[]]@($dimension,$dimension,0,0))
    $writer.Write([uint16]1)
    $writer.Write([uint16]32)
    $writer.Write([uint32]$entries[$i].Length)
    $writer.Write([uint32]$offset)
    $offset += $entries[$i].Length
  }
  foreach ($png in $entries) { $writer.Write($png) }
} finally {
  $writer.Dispose()
}
