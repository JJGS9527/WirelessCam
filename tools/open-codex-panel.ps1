# Return only a URL for the current user's in-process local panel.
# Do not log, publish or commit the URL. Its fragment is a per-process key.
[CmdletBinding()]
param(
  [string]$Exe,
  [string]$DataDir,
  [string]$MediaDir,
  [switch]$Demo,
  [switch]$Screen,
  [switch]$CopyLink
)
$ErrorActionPreference = 'Stop'
if (!$Exe) {
  $Exe = Join-Path $PSScriptRoot 'WirelessCam.exe'
  if (!(Test-Path -LiteralPath $Exe -PathType Leaf)) {
    $Exe = Join-Path (Split-Path $PSScriptRoot -Parent) 'pc\build\RelWithDebInfo\WirelessCam.exe'
  }
}
if (!$DataDir) { $DataDir = Join-Path $env:LOCALAPPDATA 'WirelessCam' }
$DataDir = [IO.Path]::GetFullPath($DataDir)
$sessionFile = Join-Path $DataDir 'panel-session.json'
function Get-WirelessCamPanel {
  if (!(Test-Path -LiteralPath $sessionFile -PathType Leaf)) { return }
  try {
    $info = Get-Content -LiteralPath $sessionFile -Raw -Encoding utf8 | ConvertFrom-Json
    if ($info.url -cnotmatch '^http://127\.0\.0\.1:\d{1,5}/#[0-9a-f]{64}$') { return }
    $running = Get-Process -Id $info.pid -ErrorAction Stop
    if ($running.ProcessName -ne 'WirelessCam') { return }
    return $info.url
  } catch { return }
}
$url = Get-WirelessCamPanel
if (!$url) {
  if (!(Test-Path -LiteralPath $Exe -PathType Leaf)) { throw "Build WirelessCam.exe first or pass -Exe." }
  $Exe = (Get-Item -LiteralPath $Exe).FullName
  function ConvertTo-PanelArgument([string]$Path) {
    $full = [IO.Path]::GetFullPath($Path).TrimEnd('\')
    if ($full -match '^[a-z]:$') { $full += '\.' }
    return '"' + $full + '"'
  }
  $argv = @('--panel', '--data-dir', (ConvertTo-PanelArgument $DataDir))
  if ($Demo) { $argv += '--demo' }
  if ($Screen) { $argv += '--screen' }
  if ($MediaDir) {
    $argv += @('--media-dir', (ConvertTo-PanelArgument $MediaDir))
  }
  $process = Start-Process -FilePath $Exe -WorkingDirectory (Split-Path $Exe -Parent) -ArgumentList $argv -WindowStyle Hidden -PassThru
  $deadline = [datetime]::UtcNow.AddSeconds(60)
  do {
    Start-Sleep -Milliseconds 150
    $url = Get-WirelessCamPanel
    if ($url) { break }
    if ($process.HasExited) {
      if ($process.ExitCode -eq 4) { throw 'Project in use or unwritable. Close the standalone app before opening its panel.' }
      throw "WirelessCam panel failed to start ($($process.ExitCode))."
    }
  } while ([datetime]::UtcNow -lt $deadline)
  if (!$url) { throw 'Timed out while starting WirelessCam.' }
}
if ($CopyLink) {
  Set-Clipboard -Value $url
  Write-Output 'Copied the local session URL. Paste it into the Codex side browser on this PC.'
} else {
  Write-Output $url
}
