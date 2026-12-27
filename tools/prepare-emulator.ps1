# Create an empty data image for this checkout's disposable Android 12 AVD.
# The platform image can ship a 1 MiB zero-filled placeholder which e2fsck
# cannot resize. Never overwrite an existing AVD or format a physical device.
param([switch]$Stop)
$ErrorActionPreference = 'Stop'
$port = $env:WCAM_EMULATOR_PORT
if (!$port) { $port = '5560' }
if ($port -notmatch '^[1-9][0-9]{3,4}$' -or [int]$port -gt 65534 -or [int]$port % 2) {
    throw 'Set WCAM_EMULATOR_PORT to an even emulator console port, for example 5560.'
}
$link = & (Join-Path $PSScriptRoot 'android-tools.ps1') -Tool link
$avd = Join-Path $link 'avd\wcam31.avd'

if ($Stop) {
    # A port may have been reused, including by another checkout of this repository.
    $adb = & (Join-Path $PSScriptRoot 'android-tools.ps1') -Tool adb
    $serial = "emulator-$port"
    $response = @(& $adb -s $serial emu avd path)
    if ($LASTEXITCODE -ne 0 -or !$response -or $response[0].Trim() -ne $avd) {
        throw "Refusing to stop $serial because its AVD path does not match this checkout."
    }
    & $adb -s $serial emu kill
    if ($LASTEXITCODE -ne 0) { throw "Could not stop $serial." }
    return
}

[IO.Directory]::CreateDirectory($avd) | Out-Null
$userData = Join-Path $avd 'userdata-qemu.img'
if (Test-Path -LiteralPath $userData) { return }
$platformTools = Split-Path (& (Join-Path $PSScriptRoot 'android-tools.ps1') -Tool adb) -Parent
$makeFs = Join-Path $platformTools 'mke2fs.exe'
if (!(Test-Path -LiteralPath $makeFs)) { throw 'Install Android SDK Platform-Tools (mke2fs.exe is required).' }
$previous = $env:MKE2FS_CONFIG
$staging = Join-Path $avd ('new-' + [Guid]::NewGuid().ToString('N') + '.img')
try {
    $env:MKE2FS_CONFIG = Join-Path $platformTools 'mke2fs.conf'
    & $makeFs -q -t ext4 -b 4096 -m 0 -L data $staging 1572864
    if ($LASTEXITCODE -ne 0 -or (Get-Item -LiteralPath $staging).Length -ne 6GB) {
        throw 'Could not initialize the empty AVD data image. Check free disk space and Platform-Tools.'
    }
    [IO.File]::Move($staging, $userData)
} finally {
    $env:MKE2FS_CONFIG = $previous
    if ([IO.File]::Exists($staging)) { [IO.File]::Delete($staging) }
}
