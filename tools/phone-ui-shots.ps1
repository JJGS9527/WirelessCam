# Use an explicit device, and put its rotation settings back even if a screenshot fails.
[CmdletBinding()]
param([Parameter(Mandatory=$true)][string]$Serial)
$ErrorActionPreference = 'Stop'
$adb = & (Join-Path $PSScriptRoot 'android-tools.ps1') -Tool adb
$out = Join-Path (Split-Path $PSScriptRoot -Parent) 'pc\build\phone-ui'
[IO.Directory]::CreateDirectory($out) | Out-Null
$activity = 'com.mg.wirelesscam/.MainActivity'
function Invoke-DeviceShell {
    $result = & $adb -s $Serial shell @args
    if ($LASTEXITCODE) { throw 'adb shell failed' }
    $result
}
function Save-UiShot([string]$State, [string]$FileName) {
    Invoke-DeviceShell am start -n $activity --es uiDemo $State | Out-Null
    Start-Sleep -Milliseconds 2500
    & (Join-Path $PSScriptRoot 'emu-shot.cmd') $Serial (Join-Path $out "$FileName.png")
    if ($LASTEXITCODE) { throw 'Screenshot failed.' }
}
$auto = (Invoke-DeviceShell settings get system accelerometer_rotation).Trim()
$angle = (Invoke-DeviceShell settings get system user_rotation).Trim()
if ($auto -notmatch '^[01]$' -or $angle -notmatch '^[0-3]$') { throw 'Cannot determine original rotation.' }
try {
    Invoke-DeviceShell settings put system accelerometer_rotation 0
    Invoke-DeviceShell settings put system user_rotation 0
    Save-UiShot none 01-waiting
    Save-UiShot connected 02-connected
    Save-UiShot recording 03-recording
    Save-UiShot error 04-error
    Invoke-DeviceShell settings put system user_rotation 1
    Save-UiShot none 11-land-waiting
    Save-UiShot recording 12-land-recording
} finally {
    & $adb -s $Serial shell settings put system user_rotation $angle | Out-Null
    & $adb -s $Serial shell settings put system accelerometer_rotation $auto | Out-Null
    & $adb -s $Serial shell am start -n $activity | Out-Null
}
'DONE' | Out-File -LiteralPath (Join-Path $out 'shots.log') -Encoding ascii
