# Real-phone sync check (run by hand; needs the paired phone, close to the PC speaker).
# Records 26 s while the PC speaker plays ticks, keeps the pieces (WCAM_KEEP_WORK=1), then
# measures how far the PC sound in the merged video is from the phone's own sound.
# Usage: pwsh -NoProfile -File tools\phone-sync.ps1 [save folder]   (default: <repo>\录制文件)
# Output: pc\build\ui-test\phone-sync\ (screenshots, script.log, sync.log; last line SYNC ...)
param([string]$SaveFolder)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
if (-not $SaveFolder) { $SaveFolder = Join-Path $root '录制文件' }
$out = Join-Path $root 'pc\build\ui-test\phone-sync'
if (Test-Path $out) { Remove-Item $out -Recurse -Force }
New-Item -ItemType Directory $out | Out-Null
$check = Join-Path $PSScriptRoot 'sync_check.py'
$ticks = Join-Path $out 'ticks.wav'
python $check ticks $ticks
$work = Join-Path $SaveFolder '.work'
$before = @{}
if (Test-Path $work) { foreach ($f in Get-ChildItem $work -Filter 'VID_*.mp4') { $before[$f.Name] = 1 } }

$env:WCAM_KEEP_WORK = '1'
$exe = Join-Path $root 'pc\build\RelWithDebInfo\WirelessCam.exe'
$script = Join-Path $root 'pc\tests\phone-sync.txt'
$app = Start-Process -FilePath $exe -ArgumentList @('--script', "`"$script`"", '--out', "`"$out`"") -PassThru
Start-Sleep -Seconds 9
(New-Object System.Media.SoundPlayer $ticks).PlaySync()
if (-not $app.WaitForExit(180000)) { Stop-Process -Id $app.Id -Force; throw 'the app did not finish' }

$new = $null
foreach ($f in Get-ChildItem $work -Filter 'VID_*.mp4') {
  if (-not $before.ContainsKey($f.Name) -and $f.Name -notlike '*.merging.mp4') { $new = $f }
}
if (-not $new) { throw "no new original in $work (was the recording merged?)" }
$merged = Join-Path $SaveFolder $new.Name
if (-not (Test-Path $merged)) { throw "no merged file $merged" }
python $check compare $new.FullName $merged 2>&1 | Tee-Object -FilePath (Join-Path $out 'sync.log')
