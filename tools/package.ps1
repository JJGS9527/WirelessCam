# Builds local archives from an explicit list. Do not collect a whole build or settings directory.
[CmdletBinding()]
param(
  [ValidateSet('RelWithDebInfo', 'Release')][string]$Configuration = 'RelWithDebInfo',
  [string]$Destination,
  [string]$RuntimeDir,
  [string]$RustVendor,
  [string]$InnoCompiler,
  [switch]$Installer,
  [switch]$PcOnly,
  [switch]$IncludeIOS,
  [string]$BuildDir,
  [switch]$ScreenChecksOnly
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'archive-tools.ps1')
$root = Split-Path $PSScriptRoot -Parent
if (!$Destination) { $Destination = Join-Path $root 'publish' }
$Destination = [IO.Path]::GetFullPath($Destination)
$build = if ($BuildDir) { (Resolve-Path -LiteralPath $BuildDir).Path } else { Join-Path $root "pc\build\$Configuration" }
$versionText = Get-Content -LiteralPath (Join-Path $root 'pc\CMakeLists.txt') -Raw -Encoding utf8
if ($versionText -notmatch 'project\(WirelessCam VERSION ([0-9.]+) ') { throw 'Missing PC version' }
$version = $Matches[1]
$release = "WirelessCam-$version-win-x64"
$exeInfo = [Diagnostics.FileVersionInfo]::GetVersionInfo((Join-Path $build 'WirelessCam.exe'))
if ($exeInfo.ProductVersion -ne $version) {
  throw "Rebuild the desktop application before packaging. Expected $version, found $($exeInfo.ProductVersion)."
}
if ($Configuration -eq 'Release') {
  # Scan both UTF-8 and UTF-16LE without assuming any alignment in the PE.
  $raw = [Text.Encoding]::GetEncoding(28591)
  $binary = $raw.GetString([IO.File]::ReadAllBytes((Join-Path $build 'WirelessCam.exe')))
  foreach ($prefix in @($root,$build,$env:USERPROFILE,$env:CARGO_HOME,$env:RUSTUP_HOME)) {
    if (!$prefix -or $prefix.Length -lt 5) { continue }
    foreach ($name in @($prefix.Replace('/','\'),$prefix.Replace('\','/'))) {
      foreach ($encoding in @([Text.Encoding]::UTF8,[Text.Encoding]::Unicode)) {
        $needle = $raw.GetString($encoding.GetBytes($name))
        if ($binary.IndexOf($needle,[StringComparison]::OrdinalIgnoreCase) -ge 0) {
          throw 'Release executable contains a local build or user path. Check WinRT and Rust path handling.'
        }
      }
    }
  }
}
$files = @('WirelessCam.exe')
foreach ($lib in @('avcodec','avformat','avutil','swresample','swscale')) {
  $names = @(Get-ChildItem -LiteralPath $build -File -Filter "$lib-*.dll")
  if ($names.Count -ne 1) { throw "Expected only one version of $lib in $build" }
  $files += $names[0].Name
}
$crtFile = Join-Path $build 'msvc-runtime.txt'
$staticCrt = (Test-Path -LiteralPath $crtFile) -and ((Get-Content -Raw -LiteralPath $crtFile).Trim() -eq 'MultiThreaded')
if (!$staticCrt -and !$RuntimeDir) {
  $vc = (& (Join-Path $PSScriptRoot 'vs-tools.ps1') | Where-Object { $_ -like 'VCVARS=*' }) -replace '^VCVARS=', ''
  if (!$vc) { throw 'Pass -RuntimeDir pointing at the x64 Microsoft.VC143.CRT directory.' }
  $vcRoot = Split-Path (Split-Path (Split-Path $vc -Parent) -Parent) -Parent
  $versions = Get-ChildItem -LiteralPath (Join-Path $vcRoot 'Redist\MSVC') -Directory |
    Where-Object { $_.Name -match '^\d+(\.\d+)+$' } | Sort-Object { [version]$_.Name } -Descending
  foreach ($dir in $versions) {
    $crt = Get-ChildItem -LiteralPath (Join-Path $dir.FullName 'x64') -Filter 'Microsoft.VC*.CRT' -Directory -ErrorAction SilentlyContinue |
      Where-Object { Test-Path -LiteralPath (Join-Path $_.FullName 'vcruntime140_1.dll') } | Select-Object -First 1
    if ($crt) { $RuntimeDir = $crt.FullName; break }
  }
}
if (!$staticCrt -and !$RuntimeDir) { throw 'Visual C++ runtime not found.' }
if ($Installer -and ($Configuration -ne 'Release' -or !$staticCrt -or !$PcOnly)) {
  throw 'For public packaging use -Configuration Release -PcOnly -Installer after rebuilding Release.'
}
$work = Join-Path $root ('pc\build\package-' + [Guid]::NewGuid().ToString('N'))
$stage = Join-Path $work $release
[IO.Directory]::CreateDirectory($stage) | Out-Null
[IO.Directory]::CreateDirectory($Destination) | Out-Null
foreach ($file in $files) { Copy-Item -LiteralPath (Join-Path $build $file) -Destination $stage }
if (!$staticCrt) {
  foreach ($file in 'vcruntime140.dll','vcruntime140_1.dll','msvcp140.dll') {
    Copy-Item -LiteralPath (Join-Path $RuntimeDir $file) -Destination $stage
  }
}
$sdk = (Get-Content -LiteralPath (Join-Path $build 'ffmpeg-dir.txt') -Raw -Encoding utf8).Trim()
$license = Join-Path $sdk 'LICENSE.txt'
if (!(Test-Path -LiteralPath $license -PathType Leaf)) { throw 'Missing FFmpeg LICENSE.txt in the SDK used to build this app.' }
Copy-Item -LiteralPath $license -Destination (Join-Path $stage 'FFmpeg-LICENSE.txt')
foreach ($notice in 'LICENSE','THIRD_PARTY_NOTICES.md') {
  Copy-Item -LiteralPath (Join-Path $root $notice) -Destination $stage
}
Copy-Item -LiteralPath (Join-Path $root 'docs\quick-start.md') -Destination (Join-Path $stage '使用说明.md')
Copy-Item -LiteralPath (Join-Path $root 'docs\preview-prompter.jpg') -Destination $stage
Copy-Item -LiteralPath (Join-Path $root 'docs\screen-recording.md') -Destination $stage
Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'open-codex-panel.ps1') -Destination $stage
Set-Content -LiteralPath (Join-Path $stage '复制 Codex 面板地址.cmd') -Encoding ascii -Value @(
  '@echo off',
  'powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0open-codex-panel.ps1" -CopyLink',
  'pause'
)
Set-Content -LiteralPath (Join-Path $stage '离线剪辑.cmd') -Encoding ascii -Value '@start "" "%~dp0WirelessCam.exe" --offline'
Set-Content -LiteralPath (Join-Path $stage '屏幕录制.cmd') -Encoding ascii -Value '@start "" "%~dp0WirelessCam.exe" --screen'
Set-Content -LiteralPath (Join-Path $stage '演示模式.cmd') -Encoding ascii -Value '@start "" "%~dp0WirelessCam.exe" --demo'
Set-Content -LiteralPath (Join-Path $stage 'iPhone演示.cmd') -Encoding ascii -Value '@start "" "%~dp0WirelessCam.exe" --demo-iphone'
if ($Configuration -eq 'Release') {
  if (!$RustVendor) {
    $RustVendor = Join-Path $work 'crates'
    & cargo vendor --locked --versioned-dirs --manifest-path (Join-Path $root 'pc\core\Cargo.toml') $RustVendor | Out-Null
    if ($LASTEXITCODE -ne 0) { throw 'Could not collect locked Rust dependencies.' }
  }
  & python (Join-Path $PSScriptRoot 'collect-rust-notices.py') $RustVendor (Join-Path $stage 'Rust-NOTICES.txt')
  if ($LASTEXITCODE -ne 0) { throw 'Could not collect Rust notices.' }
}
$zip = Join-Path $work "$release.zip"
[IO.Compression.ZipFile]::CreateFromDirectory($stage, $zip, [IO.Compression.CompressionLevel]::Fastest, $true, [Text.Encoding]::UTF8)
# Test the unpacked archive at a fixed client size on all supported displays.
$check = Join-Path $work '解压验证'
[IO.Compression.ZipFile]::ExtractToDirectory($zip, $check, [Text.Encoding]::UTF8)
$app = Join-Path (Join-Path $check $release) 'WirelessCam.exe'
function Test-PackageUI([string]$ScriptName, [string]$FolderName, [string]$Mode = '--demo') {
  $outDir = Join-Path $work $FolderName
  [IO.Directory]::CreateDirectory($outDir) | Out-Null
  $test = Join-Path $root "pc\tests\$ScriptName.txt"
  $media = Join-Path $outDir 'media'
  [IO.Directory]::CreateDirectory($media) | Out-Null
  & $app $Mode --data-dir (Join-Path $outDir 'data') --media-dir $media --script $test --out $outDir | Out-Null
  $log = Join-Path $outDir 'script.log'
  if ($LASTEXITCODE -ne 0 -or !(Select-String -LiteralPath $log -Pattern '^SCRIPT_DONE failures=0$' -Quiet)) {
    throw "Packaged UI check failed. See $outDir."
  }
  "Test report $log"
}
Test-PackageUI 'ui-screen' 'screen'
Test-PackageUI 'ui-screen-launch' 'screen-launch' '--screen'
if (!$ScreenChecksOnly) {
  Test-PackageUI 'ui-workspace' 'smoke'
  Test-PackageUI 'ui-prompt-overlay' 'prompt'
  Test-PackageUI 'ui-framing' 'framing'
}
if ($IncludeIOS) {
  Test-PackageUI 'ui-iphone' 'iphone'
  Test-PackageUI 'ui-iphone-launch' 'iphone-launch' '--demo-iphone'
}
$artifacts = @($zip)
if ($Installer) {
  if (!$InnoCompiler) {
    $inno = Get-Command ISCC.exe -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($inno) { $InnoCompiler = $inno.Source }
    else {
      $InnoCompiler = @("$env:LOCALAPPDATA\Programs\Inno Setup 6\ISCC.exe", "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe") |
        Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } | Select-Object -First 1
    }
  }
  if (!$InnoCompiler) { throw 'Install Inno Setup 6 or pass -InnoCompiler with the path to ISCC.exe.' }
  $icon = Join-Path $build 'WirelessCam.ico'
  & $InnoCompiler /Qp "/DAppVersion=$version" "/DStage=$stage" "/DAppIcon=$icon" "/O$work" "/F$release-setup" (Join-Path $PSScriptRoot 'WirelessCam.iss')
  if ($LASTEXITCODE -ne 0) { throw 'Inno Setup failed.' }
  $artifacts += (Join-Path $work "$release-setup.exe")
}
if (!$PcOnly) {
  $apkDir = Join-Path $root 'android\app\build\outputs\apk\debug'
  $apkMetadata = Get-Content -LiteralPath (Join-Path $apkDir 'output-metadata.json') -Raw -Encoding utf8 | ConvertFrom-Json
  if ($apkMetadata.applicationId -ne 'com.mg.wirelesscam') {
    throw 'Build the regular Android app before packaging (omit -PfaceQa).'
  }
  $apkInfo = $apkMetadata.elements[0]
  $apk = Join-Path $work ("WirelessCam-" + $apkInfo.versionName + "-android-debug.apk")
  Copy-Item -LiteralPath (Join-Path $apkDir $apkInfo.outputFile) -Destination $apk
  $artifacts += $apk
}
if ($IncludeIOS) {
  $projectCheck = Join-Path $root 'ios\Tests\check-project.py'
  & python $projectCheck --package $work
  if ($LASTEXITCODE -ne 0) { throw 'iOS source package check failed.' }
  $sources = @(Get-ChildItem -LiteralPath $work -File -Filter 'WirelessCam-*-ios-source.zip')
  if ($sources.Count -ne 1) { throw 'Expected one iOS source archive.' }
  $artifacts += $sources[0].FullName
}
$checksums = foreach ($file in $artifacts) {
  $name = Split-Path $file -Leaf
  $output = Join-Path $Destination $name
  Copy-Item -LiteralPath $file -Destination $output -Force
  $hash = Get-WirelessCamSha256 $output
  if ($hash -ne (Get-WirelessCamSha256 $file)) { throw "Copy failed: $output" }
  "$hash  $name"
}
Set-Content -LiteralPath (Join-Path $Destination 'SHA256SUMS.txt') -Value $checksums -Encoding ascii
"Verified $Destination"
$checksums
