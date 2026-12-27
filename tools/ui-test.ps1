# Run scripts directly, keeping test state separate from the user's phone and recordings.
[CmdletBinding(DefaultParameterSetName = 'One')]
param(
  [Parameter(Mandatory, Position = 0, ParameterSetName = 'One')]
  [ValidatePattern('^(ui|files|phone)-[a-z0-9-]+$')][string]$Name,
  [Parameter(Mandatory, ParameterSetName = 'All')][switch]$All,
  [Parameter(ParameterSetName = 'One')][ValidatePattern('^\d+x\d+$')][string]$Size,
  [Parameter(ParameterSetName = 'One')][string]$RestoreData,
  [switch]$SkipHardware
)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$base = [IO.Path]::GetFullPath((Join-Path $root 'pc\build\ui-test'))
$tests = Join-Path $root 'pc\tests'
$exe = Join-Path $root 'pc\build\RelWithDebInfo\WirelessCam.exe'
if (!(Test-Path -LiteralPath $exe -PathType Leaf)) { throw "Build the application first: $exe" }
[IO.Directory]::CreateDirectory($base) | Out-Null
$summary = Join-Path $base 'summary.log'
if ($All) {
  $names = (Get-ChildItem -LiteralPath $tests -Filter 'ui-*.txt' -File |
            Where-Object { $_.BaseName -notin 'ui-idle', 'ui-busy' -and
                           !($SkipHardware -and $_.BaseName -like 'ui-real-*') } |
            Sort-Object Name).BaseName
  if (!$names) { throw 'No UI tests found.' }
  Set-Content -LiteralPath $summary -Value '' -NoNewline -Encoding utf8
} else { $names = @($Name) }

$failures = 0
foreach ($id in $names) {
  if ($id -notmatch '^(ui|files|phone)-[a-z0-9-]+$') { throw "Invalid script name: $id" }
  $scriptFile = Join-Path $tests "$id.txt"
  if (!(Test-Path -LiteralPath $scriptFile -PathType Leaf)) { throw "Unknown script: $scriptFile" }
  $out = [IO.Path]::GetFullPath((Join-Path $base $id))
  if ([IO.Path]::GetDirectoryName($out) -ne $base) { throw "Invalid test output path: $out" }
  [IO.Directory]::CreateDirectory($out) | Out-Null
  $log = Join-Path $out 'script.log'
  $options = @('--script', $scriptFile, '--out', $out)
  if ($id -like 'files-*' -or $id -like 'ui-real-*') {
    $data = Join-Path $out ('data-' + [Guid]::NewGuid().ToString('N'))
    [IO.Directory]::CreateDirectory($data) | Out-Null
    if ($RestoreData) {
      Copy-Item -LiteralPath (Join-Path $RestoreData 'timeline.json') -Destination $data
    }
    Set-Content -LiteralPath (Join-Path $out 'latest-data.txt') -Value $data -Encoding utf8
    $options += @('--data-dir', $data)
    if ($id -like 'files-*') { $options += '--offline' }
  } elseif ($id -like 'ui-*') {
    $options += if ($id -eq 'ui-iphone-launch') { '--demo-iphone' } else { '--demo' }
    $options += @('--data-dir', (Join-Path $out 'demo-data'))
  }
  # Only explicitly selected phone-* scripts run against the paired phone.
  # Coordinate-based scripts were recorded in a 2048 x 1081 logical client.
  # Scripts with their own size command can still resize the window afterwards.
  if ($Size) { $options += @('--size', $Size) }
  elseif ($id -like 'files-*' -or ($id -like 'ui-*' -and $id -notin 'ui-busy', 'ui-idle')) {
    $options += @('--size', '2048x1081')
  }
  Set-Content -LiteralPath $log -Value '' -NoNewline -Encoding utf8
  & $exe @options | Out-Null
  $code = $LASTEXITCODE
  $result = Get-Content -LiteralPath $log -Encoding utf8
  $done = @($result | Where-Object { $_ -match '^SCRIPT_DONE' })
  if ($code -ne 0 -or $done.Count -ne 1 -or $done[0] -ne 'SCRIPT_DONE failures=0') {
    ++$failures
    $result | Where-Object { $_ -match '^(FAIL|ERROR)' }
  }
  Add-Content -LiteralPath $log -Value "APP_EXIT=$code" -Encoding utf8
  $status = "$id  $($done -join ' ') APP_EXIT=$code"
  $status
  if ($All) { Add-Content -LiteralPath $summary -Value $status -Encoding utf8 }
}
if ($failures) { throw "$failures test(s) failed. Logs in $base" }
