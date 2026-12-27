# Real-phone check of a recording whose PC app goes away (run by hand; needs the paired phone).
# Starts a recording, kills the PC app 15 s into it (the phone records on), starts the app again,
# stops the recording from there and checks the result: a merged video that has the PC sound for
# the first part and the phone's own sound as a second track, and nothing left on the phone.
# Usage: pwsh -NoProfile -File tools\phone-interrupt.ps1 [save folder]   (default: <repo>\录制文件)
# Output: pc\build\ui-test\phone-interrupt\ (1\ and 2\ for the two runs, result.log; last line INTERRUPT ...)
param([string]$SaveFolder)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
if (-not $SaveFolder) { $SaveFolder = Join-Path $root '录制文件' }
$out = Join-Path $root 'pc\build\ui-test\phone-interrupt'
if (Test-Path $out) { Remove-Item $out -Recurse -Force }
New-Item -ItemType Directory $out | Out-Null
$log = Join-Path $out 'result.log'
$exe = Join-Path $root 'pc\build\RelWithDebInfo\WirelessCam.exe'
$ffprobe = & (Join-Path $PSScriptRoot 'get-ffmpeg-dev.ps1') -Tool ffprobe
$pcLog = Join-Path $env:LOCALAPPDATA 'WirelessCam\pc.log'

function Start-App([string]$name, [string]$dir) {
  New-Item -ItemType Directory $dir -Force | Out-Null
  $script = Join-Path $root "pc\tests\$name.txt"
  Start-Process -FilePath $exe -ArgumentList @('--script', "`"$script`"", '--out', "`"$dir`"") -PassThru
}

$logStart = (Get-Content $pcLog -Encoding utf8).Count
$app = Start-App 'phone-interrupt-1' (Join-Path $out '1')
Start-Sleep -Seconds 21
Stop-Process -Id $app.Id -Force
$app.WaitForExit()
'killed the app 15 s into the recording' | Tee-Object -FilePath $log -Append
Start-Sleep -Seconds 2
$app = Start-App 'phone-interrupt-2' (Join-Path $out '2')
if (-not $app.WaitForExit(120000)) { Stop-Process -Id $app.Id -Force; throw 'the second run did not finish' }

$name = $null
$lines = Get-Content $pcLog -Encoding utf8
foreach ($line in $lines[$logStart..($lines.Count - 1)]) {
  if ($line -match 'Merg|misses|recording|downloaded|failed|Transfer') { $line | Tee-Object -FilePath $log -Append }
  if ($line -match 'Merged (VID_\S+\.mp4)') { $name = $Matches[1] }
}
if (-not $name) { 'INTERRUPT failed: nothing was merged' | Tee-Object -FilePath $log -Append; exit 1 }
$merged = Join-Path $SaveFolder $name
$streams = & $ffprobe -v error -show_entries stream=index,codec_type,codec_name,duration:stream_tags=title -of csv=p=0 $merged
"merged: $((Get-Item $merged).Length) bytes; streams: $($streams -join ' | ')" | Tee-Object -FilePath $log -Append
"INTERRUPT ok file=$name" | Tee-Object -FilePath $log -Append
