# Editing check with real recordings (no phone needed; three videos in the save folder, see
# pc\tests\files-edit.txt): adds them to the timeline, plays, splits, exports to
# pc\build\ui-test\files-edit\export.mp4, then checks that file against the timeline the app
# saved (tools\export_check.py: every frame and the sound compared with the sources).
# Usage: pwsh -NoProfile -File tools\files-edit.ps1 [-CheckOnly]     Last line: CHECK ok|failed ...
#   -CheckOnly: only the check, of the last run's export.
param([switch]$CheckOnly)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$out = Join-Path $root 'pc\build\ui-test\files-edit'
$export = Join-Path $out 'export.mp4'
if (-not $CheckOnly) {
  $previous = $env:WCAM_EXPORT_TO
  $env:WCAM_EXPORT_TO = $export
  try {
    $started = [DateTime]::UtcNow
    & (Join-Path $PSScriptRoot 'ui-test.ps1') files-edit
    if (!(Test-Path -LiteralPath $export) -or (Get-Item -LiteralPath $export).LastWriteTimeUtc -lt $started) {
      throw 'This run did not produce a new file.'
    }
  } finally { $env:WCAM_EXPORT_TO = $previous }
}
if (!(Test-Path -LiteralPath $export)) { throw 'Nothing was exported.' }
$current = Join-Path $out 'latest-data.txt'
$data = if (Test-Path -LiteralPath $current) { (Get-Content -LiteralPath $current -Raw -Encoding utf8).Trim() }
        else { Join-Path $out 'data' }
$timeline = Get-Content -LiteralPath (Join-Path $data 'timeline.json') -Raw -Encoding utf8 | ConvertFrom-Json
$specs = @()
foreach ($t in $timeline.takes) { $specs += "$($t.path):$($t.in):$($t.in + $t.length)" }
"timeline: $($specs -join ' | ')"
python (Join-Path $PSScriptRoot 'export_check.py') $export @specs
if ($LASTEXITCODE -ne 0) { throw 'The exported file failed validation.' }
if (!$CheckOnly) { & (Join-Path $PSScriptRoot 'ui-test.ps1') files-restore -RestoreData $data }
