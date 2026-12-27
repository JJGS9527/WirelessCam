# Shared by the Windows setup, emulator and device checks. Prints a single path, UTF-8.
param([ValidateSet('adb','emulator','sdk','link')][string]$Tool = 'adb')
$ErrorActionPreference = 'Stop'
[Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)
$root = Split-Path -Parent $PSScriptRoot
if ($Tool -eq 'link') {
    # Each checkout gets its own short emulator path, even on machines with multiple checkouts.
    $work = Join-Path $root 'pc\build\android-emu'
    [IO.Directory]::CreateDirectory($work) | Out-Null
    $hash = [Security.Cryptography.SHA256]::Create().ComputeHash([Text.Encoding]::UTF8.GetBytes($work))
    $link = Join-Path $env:TEMP ('wcam-emu-' + [BitConverter]::ToString($hash,0,8).Replace('-',''))
    if (!(Test-Path -LiteralPath $link)) {
        New-Item -ItemType Junction -Path $link -Target $work | Out-Null
    }
    $item = Get-Item -LiteralPath $link
    if ($item.LinkType -ne 'Junction' -or @($item.Target)[0] -ne $work) { throw 'Unexpected emulator junction target.' }
    return $link
}
$roots = @($env:ANDROID_HOME, $env:ANDROID_SDK_ROOT)
$properties = Join-Path $root 'android\local.properties'
if (Test-Path -LiteralPath $properties) {
    foreach ($line in Get-Content -LiteralPath $properties -Encoding utf8) {
        if ($line -match '^\s*sdk\.dir\s*=\s*(.+?)\s*$') {
            $roots += $Matches[1].Replace('\:',':').Replace('\\','\').Replace('\ ',' ')
        }
    }
}
$part = if ($Tool -eq 'emulator') { 'emulator\emulator.exe' } else { 'platform-tools\adb.exe' }
$exe = Get-Command (Split-Path $part -Leaf) -CommandType Application -ErrorAction SilentlyContinue
if ($exe) { $roots += Split-Path (Split-Path $exe.Source -Parent) -Parent }
if ($env:LOCALAPPDATA) { $roots += Join-Path $env:LOCALAPPDATA 'Android\Sdk' }
foreach ($sdk in $roots) {
    if (!$sdk) { continue }
    if ($Tool -eq 'sdk') {
        if (Test-Path -LiteralPath (Join-Path $sdk 'platforms') -PathType Container) { return [IO.Path]::GetFullPath($sdk) }
    } else {
        $path = Join-Path $sdk $part
        if (Test-Path -LiteralPath $path -PathType Leaf) { return [IO.Path]::GetFullPath($path) }
    }
}
if ($Tool -ne 'sdk' -and $exe) { return $exe.Source }
throw "Cannot find Android $Tool. Set ANDROID_HOME, android/local.properties (sdk.dir) or PATH."
