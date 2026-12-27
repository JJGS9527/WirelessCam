# Real-phone resume check (run by hand; needs the paired phone). Records 60 s, kills the PC app
# in the middle of the download, starts it again and checks that the job resumes from the part
# already on disk and ends with a merged video in the save folder.
# Usage: pwsh -NoProfile -File tools\phone-resume.ps1 [save folder]   (default: <repo>\录制文件)
# Output: pc\build\ui-test\phone-resume\ (1\ and 2\ for the two runs, resume.log; last line RESUME ...)
param([string]$SaveFolder)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
if (-not $SaveFolder) { $SaveFolder = Join-Path $root '录制文件' }
$out = Join-Path $root 'pc\build\ui-test\phone-resume'
if (Test-Path $out) { Remove-Item $out -Recurse -Force }
New-Item -ItemType Directory $out | Out-Null
$log = Join-Path $out 'resume.log'
$exe = Join-Path $root 'pc\build\RelWithDebInfo\WirelessCam.exe'
$work = Join-Path $SaveFolder '.work'
$ffprobe = & (Join-Path $PSScriptRoot 'get-ffmpeg-dev.ps1') -Tool ffprobe

# The size of a file another process is still writing (the folder listing is only updated when
# the writer closes it).
function Get-OpenSize([string]$path) {
  try {
    $s = [System.IO.File]::Open($path, [System.IO.FileMode]::Open, [System.IO.FileAccess]::Read,
      [System.IO.FileShare]'ReadWrite, Delete')
    try { return $s.Length } finally { $s.Dispose() }
  } catch { return 0 }
}

function Start-App([string]$name, [string]$dir) {
  New-Item -ItemType Directory $dir -Force | Out-Null
  $script = Join-Path $root "pc\tests\$name.txt"
  Start-Process -FilePath $exe -ArgumentList @('--script', "`"$script`"", '--out', "`"$dir`"") -PassThru
}

$app = Start-App 'phone-resume-1' (Join-Path $out '1')
$part = $null
$deadline = (Get-Date).AddSeconds(150)
while (-not $part -and -not $app.HasExited -and (Get-Date) -lt $deadline) {
  if (Test-Path $work) {
    foreach ($f in Get-ChildItem $work -Filter 'VID_*.mp4.part') { if ((Get-OpenSize $f.FullName) -gt 60MB) { $part = $f } }
  }
  if (-not $part) { Start-Sleep -Milliseconds 200 }
}
if (-not $app.HasExited) { Stop-Process -Id $app.Id -Force }
$app.WaitForExit()
if (-not $part) { throw 'the download never got past 60 MB' }
$name = $part.Name -replace '\.part$', ''
$cut = Get-OpenSize $part.FullName
"killed the app during the download of $name at $cut bytes" | Tee-Object -FilePath $log -Append

Start-Sleep -Seconds 2
$app = Start-App 'phone-resume-2' (Join-Path $out '2')
if (-not $app.WaitForExit(120000)) { Stop-Process -Id $app.Id -Force; throw 'the second run did not finish' }

$pcLog = Join-Path $env:LOCALAPPDATA 'WirelessCam\pc.log'
foreach ($line in Get-Content $pcLog -Encoding utf8) {
  if ($line.Contains($name)) { $line | Tee-Object -FilePath $log -Append }
}
$merged = Join-Path $SaveFolder $name
if (-not (Test-Path $merged)) { "RESUME failed: no $merged" | Tee-Object -FilePath $log -Append; exit 1 }
$streams = & $ffprobe -v error -show_entries stream=codec_type,codec_name,duration -of csv=p=0 $merged
"merged: $((Get-Item $merged).Length) bytes; streams: $($streams -join '; ')" | Tee-Object -FilePath $log -Append
"RESUME ok cut=$cut file=$name" | Tee-Object -FilePath $log -Append
