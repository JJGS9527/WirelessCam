# Downloads an Android 12 (API 31, same as the HONOR V30's HarmonyOS 4.2) emulator image into the
# project's build folder, for looking at the phone app's screen without a phone:
#   pc\build\android-emu\sdk\system-images\android-31\default\x86_64
# The user's Android SDK and ~/.android are not touched. Log: pc\build\android-emu\get-image.log
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'archive-tools.ps1')
$root = Split-Path -Parent $PSScriptRoot
$dir = Join-Path $root 'pc\build\android-emu'
$target = Join-Path $dir 'sdk\system-images\android-31\default'
$zip = Join-Path $dir 'x86_64-31_r05.zip'
$log = Join-Path $dir 'get-image.log'
New-Item -ItemType Directory -Force $target | Out-Null
'download' | Out-File $log -Encoding utf8
try {
  if (-not (Test-Path (Join-Path $target 'x86_64\system.img'))) {
    & curl.exe -q -fsSL --proto '=https' --retry 5 --retry-delay 3 --max-time 3600 -o $zip 'https://dl.google.com/android/repository/sys-img/android/x86_64-31_r05.zip' 2>&1 | Out-File $log -Append -Encoding utf8
    if ($LASTEXITCODE -ne 0) { throw "curl exit $LASTEXITCODE" }
    "downloaded $((Get-Item $zip).Length) bytes" | Out-File $log -Append -Encoding utf8
    [IO.Compression.ZipFile]::ExtractToDirectory($zip, $target)
    Remove-Item $zip
  }
  Get-ChildItem (Join-Path $target 'x86_64') | ForEach-Object { $_.Name } | Out-File $log -Append -Encoding utf8
  'DONE' | Out-File $log -Append -Encoding utf8
} catch {
  "error: $_" | Out-File $log -Append -Encoding utf8
  'FAILED' | Out-File $log -Append -Encoding utf8
  throw
}
