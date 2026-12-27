# Measures the PC app's CPU use while it runs a UI test script, e.g.:
#   pwsh tools\cpu-check.ps1 ui-busy     (recording + teleprompter scrolling)
#   pwsh tools\cpu-check.ps1 ui-idle     (nothing moving)
# Scripts run with the pretend phone (--demo), except ui-real-*: those use the real core with their
# own data folder, so they never use the paired phones of the installed app.
# Set WCAM_PROFILE=1 first to also log per-panel paint times to %LOCALAPPDATA%\WirelessCam\pc.log.
#   pwsh tools\cpu-check.ps1 files-play -Delay 7 -Seconds 6   (playing a 4K recording on the timeline)
param([string]$Test = 'ui-busy', [int]$Seconds = 4, [int]$Delay = 2)
$root = Split-Path -Parent $PSScriptRoot
$exe = Join-Path $root 'pc\build\RelWithDebInfo\WirelessCam.exe'
$out = Join-Path $root "pc\build\ui-test\$Test"
New-Item -ItemType Directory -Force $out | Out-Null
$argList = @('--script', (Join-Path $root "pc\tests\$Test.txt"), '--out', $out)
if ($Test -like 'phone-*') {
  # The real phone with the installed app's pairing.
} elseif ($Test -like 'ui-real-*' -or $Test -like 'files-*') {
  $argList += @('--data-dir', (Join-Path $out 'data'))
} else {
  $argList = @('--demo') + $argList
}
$p = Start-Process -FilePath $exe -ArgumentList $argList -PassThru
Start-Sleep -Seconds $Delay
$p.Refresh(); $t1 = $p.TotalProcessorTime.TotalMilliseconds
Start-Sleep -Seconds $Seconds
$p.Refresh(); $t2 = $p.TotalProcessorTime.TotalMilliseconds; $ws = $p.WorkingSet64
"{0}: CPU {1:N0} ms in {2} s = {3:N1}% of one core; memory {4:N0} MB" -f $Test, ($t2 - $t1), $Seconds, (($t2 - $t1) / ($Seconds * 10)), ($ws / 1MB)
if (-not $p.WaitForExit(20000)) {
  # Never leave a copy running: it would connect to the phone.
  Stop-Process -Id $p.Id -Force
  'did not exit within 20 s; stopped'
} else {
  "exit code $($p.ExitCode)"
}
