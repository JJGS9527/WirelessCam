# Resolve an existing shared SDK, or download a verified Windows x64 build.
[CmdletBinding()]
param(
    [switch]$NoDownload,
    [ValidateSet('ffmpeg','ffprobe')][string]$Tool,
    [switch]$ForCMake
)
$ErrorActionPreference = 'Stop'
if ($ForCMake) { [Console]::OutputEncoding = [Text.UTF8Encoding]::new($false) }
$dir = Join-Path $PSScriptRoot 'ffmpeg'
function Test-FFmpegSdk([string]$Path) {
    foreach ($part in 'include\libavcodec\avcodec.h','lib\avcodec.lib','bin') {
        if (!(Test-Path -LiteralPath (Join-Path $Path $part))) { return $false }
    }
    return $true
}
function Get-FFmpegLocation {
    if ($env:FFMPEG_DIR) {
        $sdk = [IO.Path]::GetFullPath($env:FFMPEG_DIR)
        if (!$Tool -and !(Test-FFmpegSdk $sdk)) {
            throw "Invalid FFMPEG_DIR: $sdk. Expected a shared x64 SDK (bin, lib, include)."
        }
        return $sdk
    }
    if (Test-Path -LiteralPath $dir) {
        $available = Get-ChildItem -LiteralPath $dir -Directory |
            Where-Object { $_.Name -match '^ffmpeg-n\d+(\.\d+)+-.*-win64-lgpl-shared-' } |
            Sort-Object { [version]($_.Name.Split('-')[1].Substring(1)) } -Descending
        foreach ($item in $available) {
            if (Test-FFmpegSdk $item.FullName) { return $item.FullName }
        }
        if ($Tool) {
            foreach ($item in Get-ChildItem -LiteralPath $dir -Directory) {
                if (Test-Path -LiteralPath (Join-Path $item.FullName "bin\$Tool.exe")) { return $item.FullName }
            }
        }
    }
}
$sdk = Get-FFmpegLocation
if ($Tool) {
    if (!$sdk) { return (Get-Command "$Tool.exe" -CommandType Application -ErrorAction Stop).Source }
    $exe = Join-Path $sdk "bin\$Tool.exe"
    if (!(Test-Path -LiteralPath $exe -PathType Leaf)) { throw "Missing $exe" }
    return $exe
}
if ($sdk) { return $sdk }
if ($NoDownload) { throw 'Set FFMPEG_DIR or run tools\get-ffmpeg-dev.ps1 before configuring CMake.' }

# Only use versioned LGPL shared builds. GitHub publishes the asset hash in the release metadata.
. (Join-Path $PSScriptRoot 'archive-tools.ps1')
[IO.Directory]::CreateDirectory($dir) | Out-Null
$log = Join-Path $dir 'get-ffmpeg-dev.log'
$api = 'https://api.github.com/repos/BtbN/FFmpeg-Builds/releases/tags/latest'
function Invoke-ReleaseDownload([string]$Url, [int]$Timeout, [string]$File) {
    $options = @('-q','--fail','--silent','--show-error','--location','--proto','=https',
                 '--connect-timeout','20','--max-time',"$Timeout")
    if ($File) { $options += @('-o',$File) }
    # Some Windows curl versions do not retry interrupted TLS transfers with --retry alone.
    foreach ($attempt in 1..3) {
        $response = & curl.exe @options $Url
        $code = $LASTEXITCODE
        if ($code -eq 0) { return $response }
        if ($attempt -eq 3 -or $code -notin 5,6,7,16,18,22,28,35,52,55,56,92) {
            throw "Release download failed (curl $code)."
        }
        "Retry after curl $code (attempt $attempt)" | Out-File -LiteralPath $log -Append -Encoding utf8
        Start-Sleep -Seconds (2 * $attempt)
    }
}
$zip = $null
$temp = $null
"Resolve $api" | Out-File -LiteralPath $log -Encoding utf8
try {
    $json = Invoke-ReleaseDownload $api 90
    $asset = ($json -join "`n" | ConvertFrom-Json).assets |
        Where-Object { $_.name -match '^ffmpeg-n(9|8)\.\d+(\.\d+)?-latest-win64-lgpl-shared-\d+(\.\d+)+\.zip$' } |
        Sort-Object { [version]($_.name.Split('-')[1].Substring(1)) } -Descending |
        Select-Object -First 1
    if (!$asset -or $asset.digest -notmatch '^sha256:([0-9a-f]{64})$') {
        throw 'A supported FFmpeg 9.x or 8.x LGPL shared archive with a SHA-256 checksum was not found.'
    }
    $hash = $Matches[1]
    $name = [IO.Path]::GetFileNameWithoutExtension($asset.name)
    $url = "https://github.com/BtbN/FFmpeg-Builds/releases/download/latest/$name.zip"
    $sdk = Join-Path $dir $name
    if (Test-Path -LiteralPath $sdk) { throw "Incomplete SDK already exists at $sdk. Move it aside first." }
    $temp = Join-Path $dir ('.download-' + [Guid]::NewGuid().ToString('N'))
    [IO.Directory]::CreateDirectory($temp) | Out-Null
    $zip = Join-Path $temp "$name.zip"
    "Download $url ($hash)" | Out-File -LiteralPath $log -Append -Encoding utf8
    Invoke-ReleaseDownload $url 1800 $zip
    if ((Get-WirelessCamSha256 $zip) -ne $hash) { throw 'FFmpeg SHA-256 mismatch.' }
    [IO.Compression.ZipFile]::ExtractToDirectory($zip, $temp)
    $extracted = Join-Path $temp $name
    if (!(Test-FFmpegSdk $extracted)) { throw 'Incomplete shared FFmpeg archive.' }
    [IO.Directory]::Move($extracted, $sdk)
    'DONE' | Out-File -LiteralPath $log -Append -Encoding utf8
    $sdk
} catch {
    "FAILED: $_" | Out-File -LiteralPath $log -Append -Encoding utf8
    throw "$_ To use a local SDK, set FFMPEG_DIR to its root folder."
} finally {
    if ($zip -and [IO.File]::Exists($zip)) { [IO.File]::Delete($zip) }
    if ($temp -and [IO.Directory]::Exists($temp) -and ![IO.Directory]::GetFileSystemEntries($temp).Length) {
        [IO.Directory]::Delete($temp)
    }
}
