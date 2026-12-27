# Run on Windows with the Swift toolchain, x64 MSVC libraries, Rust and Python 3.
# Does not require an iPhone, modify pairing data, or connect to external devices.
[CmdletBinding()]
param(
  [string]$FFmpeg,
  [switch]$SkipPreview,
  [switch]$SkipShader
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$ios = Join-Path $root 'ios'
$swiftc = (Get-Command swiftc.exe -ErrorAction Stop).Source
$frontend = Join-Path (Split-Path -Parent $swiftc) 'swift-frontend.exe'
$previousToolchain = @{}
$previousChecks = $env:WCAM_SWIFT_CHECKS
$previousSDK = $env:SDKROOT
$previousWorking = [Environment]::CurrentDirectory
$stageParent = [IO.Path]::GetFullPath([IO.Path]::GetTempPath()).TrimEnd('\')
$leaf = 'wcam-verify-' + [Guid]::NewGuid().ToString('N')
$stage = Join-Path $stageParent $leaf
New-Item -ItemType Directory -Path $stage | Out-Null

function Confirm-CheckResult([string]$Step) {
  if ($LASTEXITCODE -ne 0) { throw "$Step failed with exit $LASTEXITCODE" }
}

try {
  # Swift on Windows also needs the MSVC linker and the Windows SDK headers.
  if (!$env:INCLUDE -or !$env:LIB -or !(Get-Command cl.exe -ErrorAction SilentlyContinue)) {
    $settings = @{}
    foreach ($item in & (Join-Path $PSScriptRoot 'vs-tools.ps1')) {
      if ($item -match '^([A-Z]+)=(.+)$') { $settings[$Matches[1]] = $Matches[2] }
    }
    if (!$settings.VCVARS) { throw 'Install Visual Studio C++ x64 tools and a Windows SDK.' }
    $setup = 'call "' + $settings.VCVARS + '" -vcvars_ver=' + $settings.VCVER + ' >nul && set'
    $lines = & $env:ComSpec /d /c $setup
    Confirm-CheckResult 'Visual Studio C++ environment'
    foreach ($line in $lines) {
      if ($line -notmatch '^(INCLUDE|LIB|LIBPATH|Path|WindowsSdkDir|WindowsSDKVersion|VCINSTALLDIR|VCToolsInstallDir|UniversalCRTSdkDir|UCRTVersion)=(.*)$') { continue }
      $previousToolchain[$Matches[1]] = [Environment]::GetEnvironmentVariable($Matches[1])
      [Environment]::SetEnvironmentVariable($Matches[1], $Matches[2])
    }
  }
  & python (Join-Path $ios 'Tests\check-project.py')
  Confirm-CheckResult 'Xcode project checks'
  # Avoid passing non-ASCII source and output paths to Swift on Windows.
  $source = Join-Path $stage 'app'
  New-Item -ItemType Directory -Path $source | Out-Null
  $app = @(Get-ChildItem -LiteralPath (Join-Path $ios 'WirelessCam') -Recurse -File -Filter '*.swift')
  if (($app.Name | Sort-Object -Unique).Count -ne $app.Count) { throw 'Duplicate Swift file names' }
  foreach ($item in $app) { Copy-Item -LiteralPath $item.FullName -Destination $source }
  $core = @(Get-ChildItem -LiteralPath (Join-Path $ios 'WirelessCam\Core') -File -Filter '*.swift' |
              ForEach-Object { Join-Path $source $_.Name })
  $checks = @(Get-ChildItem -LiteralPath (Join-Path $ios 'Tests') -File -Filter '*.swift' |
                ForEach-Object { Copy-Item -LiteralPath $_.FullName -Destination $stage; Join-Path $stage $_.Name })
  $flow = @('CameraEngine.swift', 'CameraCommands.swift', 'CameraFrames.swift' |
              ForEach-Object { Join-Path $source $_ })
  $test = Join-Path $stage 'CoreChecks.exe'
  Push-Location -LiteralPath $stage
  try {
    [Environment]::CurrentDirectory = $stage
    $env:SDKROOT = $null
    $all = @(Get-ChildItem -LiteralPath $source -File -Filter '*.swift' | ForEach-Object FullName)
    & $frontend -parse -swift-version 5 -target arm64-apple-ios16.0 @all
    Confirm-CheckResult 'Swift syntax'
    "PASS iOS Swift syntax ($($all.Count) app sources, no Apple SDK type checking)"
    $env:SDKROOT = $previousSDK
    & $swiftc -swift-version 5 -D WCAM_TEST_DOUBLES -parse-as-library -whole-module-optimization -Onone -module-name WirelessCamCore -o $test @core @flow @checks
    Confirm-CheckResult 'Swift Windows build'
    # Some Windows installations do not resolve the runtime's transitive
    # dependencies from PATH. Stage Swift's own runtime alongside the test exe.
    $runtime = @($env:Path.Split(';') | Where-Object {
      $_ -and [IO.Path]::IsPathRooted($_) -and [IO.File]::Exists([IO.Path]::Combine($_,'swiftCore.dll'))
    } | Select-Object -First 1)
    if ($runtime.Count) {
      $names = @('BlocksRuntime','dispatch','Foundation','FoundationEssentials','FoundationInternationalization',
                 'FoundationNetworking','FoundationXML','_FoundationICU','swiftCore','swiftCRT','swiftDispatch',
                 'swiftObservation','swiftSwiftOnoneSupport','swiftSynchronization','swiftWinSDK',
                 'swift_Concurrency','swift_RegexParser','swift_StringProcessing','swift_Differentiation')
      foreach ($name in $names) {
        $lib = Join-Path $runtime[0] ($name + '.dll')
        if (Test-Path -LiteralPath $lib) { Copy-Item -LiteralPath $lib -Destination $stage }
      }
    }
    & $test
    Confirm-CheckResult 'Swift core'
  } finally {
    [Environment]::CurrentDirectory = $previousWorking
    $env:SDKROOT = $previousSDK
    Pop-Location
  }
  $env:WCAM_SWIFT_CHECKS = $test
  & (Join-Path $PSScriptRoot 'cargo-core.cmd') test --locked --release --test ios_peer -- --ignored
  Get-Content -LiteralPath (Join-Path $root 'pc\build\cargo-core.log') -Tail 14
  Confirm-CheckResult 'Rust and Swift loopback'
  if (!$SkipShader) {
    $clang = Join-Path (Split-Path -Parent $swiftc) 'clang.exe'
    if (!(Test-Path -LiteralPath $clang)) { $clang = (Get-Command clang.exe).Source }
    $shaderTest = Join-Path $stage 'ShaderChecks.exe'
    & $clang --driver-mode=g++ -std=c++17 -Wno-unknown-attributes -Wno-ignored-attributes -I (Join-Path $ios 'Tests\CPU') (Join-Path $ios 'Tests\check-shader.cpp') -o $shaderTest
    Confirm-CheckResult 'Clang CPU shader math build'
    & $shaderTest
    Confirm-CheckResult 'Shader math on CPU'
  }
  if (!$SkipPreview) {
    if (!$FFmpeg) { $FFmpeg = & (Join-Path $PSScriptRoot 'get-ffmpeg-dev.ps1') -Tool ffmpeg }
    & python (Join-Path $ios 'Tests\check-preview.py') $test --ffmpeg $FFmpeg
    Confirm-CheckResult 'H.264 frame and recovery check'
  }
} finally {
  foreach ($key in $previousToolchain.Keys) {
    [Environment]::SetEnvironmentVariable($key, $previousToolchain[$key])
  }
  $env:WCAM_SWIFT_CHECKS = $previousChecks
  $dir = Get-Item -LiteralPath $stage -ErrorAction SilentlyContinue
  if ($dir -and $dir.Parent.FullName -eq $stageParent -and $dir.Name -eq $leaf -and
      $dir.FullName -eq [IO.Path]::GetFullPath($stage) -and !($dir.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
    Remove-Item -LiteralPath $dir.FullName -Force -Recurse
  }
}
