# Android 12 / API 31 x86_64 for the isolated test AVD. Its SDK stays under pc\build.
# Verify any replacement against Google's sys-img/android/sys-img2-3.xml first.
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'archive-tools.ps1')
$root = Split-Path -Parent $PSScriptRoot
$dir = Join-Path $root 'pc\build\android-emu'
$target = Join-Path $dir 'sdk\system-images\android-31\default'
$image = Join-Path $target 'x86_64'
if ([IO.File]::Exists((Join-Path $image 'system.img'))) { return }
if (Test-Path -LiteralPath $image) { throw "Existing incomplete Android image. Inspect $image first." }
$url = 'https://dl.google.com/android/repository/sys-img/android/x86_64-31_r05.zip'
$hash = 'f77492768c6449a20d101a2fc0f32865a0aca6067dae6de4e94073fbceda9bca'
$log = Join-Path $dir 'get-image.log'
[IO.Directory]::CreateDirectory($target) | Out-Null
$work = Join-Path $dir ('.download-' + [Guid]::NewGuid().ToString('N'))
[IO.Directory]::CreateDirectory($work) | Out-Null
$zip = Join-Path $work 'image.zip'
"Download $url ($hash)" | Out-File -LiteralPath $log -Encoding utf8
try {
    & curl.exe -q -fsSL --proto '=https' --retry 5 --retry-delay 3 --max-time 3600 -o $zip $url
    if ($LASTEXITCODE -ne 0) { throw "curl exit $LASTEXITCODE" }
    if ((Get-WirelessCamSha256 $zip) -ne $hash) { throw 'Android SDK image SHA-256 mismatch.' }
    [IO.Compression.ZipFile]::ExtractToDirectory($zip, $work)
    $unpacked = Join-Path $work 'x86_64'
    if (![IO.File]::Exists((Join-Path $unpacked 'system.img'))) { throw 'Missing system.img.' }
    [IO.Directory]::Move($unpacked, $image)
    'DONE' | Out-File -LiteralPath $log -Append -Encoding utf8
} catch {
    "FAILED: $_" | Out-File -LiteralPath $log -Append -Encoding utf8
    throw
} finally {
    if ([IO.File]::Exists($zip)) { [IO.File]::Delete($zip) }
    if ([IO.Directory]::Exists($work) -and ![IO.Directory]::GetFileSystemEntries($work).Length) {
        [IO.Directory]::Delete($work)
    }
}
