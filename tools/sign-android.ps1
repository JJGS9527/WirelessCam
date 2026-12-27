# Sign a regular Release APK using a dedicated per-user PKCS#12. The private
# key and its Windows DPAPI protected password never go into the checkout.
[CmdletBinding()]
param(
    [string]$KeyDir = (Join-Path $env:LOCALAPPDATA 'WirelessCamSigning'),
    [string]$Destination,
    [switch]$CreateKey,
    [string]$BackupTo
)
$ErrorActionPreference = 'Stop'
if ($env:OS -ne 'Windows_NT') { throw 'This signing helper needs Windows DPAPI.' }
$root = Split-Path $PSScriptRoot -Parent
$KeyDir = [IO.Path]::GetFullPath($KeyDir)
function Assert-PrivatePath([string]$Path) {
    if ($Path.StartsWith($root + '\', [StringComparison]::OrdinalIgnoreCase) -or $Path -eq $root) {
        throw 'Keep signing material outside the repository.'
    }
}
Assert-PrivatePath $KeyDir
$key = Join-Path $KeyDir 'android-release.p12'
$secret = Join-Path $KeyDir 'android-password.dpapi'
$aliasName = 'wirelesscam'
$keytool = if ($env:JAVA_HOME) { Join-Path $env:JAVA_HOME 'bin\keytool.exe' } else { (Get-Command keytool.exe).Source }
if (![IO.File]::Exists($keytool)) { throw 'Set JAVA_HOME to a JDK.' }
if ($CreateKey -and $BackupTo) { throw 'Choose either initial signing or export.' }
if ($env:WCAM_RELEASE_STORE_SECRET -or $env:WCAM_RELEASE_EXPORT_SECRET) { throw 'Signing environment is already in use.' }
try {
    if ($CreateKey) {
        if ((Test-Path -LiteralPath $key) -or (Test-Path -LiteralPath $secret)) {
            throw 'Refusing to replace an existing key. Omit -CreateKey for updates.'
        }
        [IO.Directory]::CreateDirectory($KeyDir) | Out-Null
        $bytes = New-Object byte[] 36
        $generator = [Security.Cryptography.RandomNumberGenerator]::Create()
        try { $generator.GetBytes($bytes) } finally { $generator.Dispose() }
        $env:WCAM_RELEASE_STORE_SECRET = [Convert]::ToBase64String($bytes)
        [Array]::Clear($bytes, 0, $bytes.Length)
        $protected = ConvertTo-SecureString -String $env:WCAM_RELEASE_STORE_SECRET -AsPlainText -Force
        [IO.File]::WriteAllText($secret, (ConvertFrom-SecureString -SecureString $protected), [Text.Encoding]::ASCII)
        & $keytool -genkeypair -alias $aliasName -keyalg RSA -keysize 4096 -validity 12000 -sigalg SHA256withRSA `
            -storetype PKCS12 -keystore $key -storepass:env WCAM_RELEASE_STORE_SECRET `
            -dname 'CN=WirelessCam Android Release, O=WirelessCam'
        if ($LASTEXITCODE -ne 0) { throw 'Key creation failed. Check the private directory before proceeding.' }
    } else {
        if (![IO.File]::Exists($key) -or ![IO.File]::Exists($secret)) {
            throw 'Release key unavailable. Restore the existing key. Use -CreateKey only for a new application.'
        }
        $protected = ConvertTo-SecureString -String ([IO.File]::ReadAllText($secret))
        $env:WCAM_RELEASE_STORE_SECRET = [Net.NetworkCredential]::new('', $protected).Password
    }
    if ($BackupTo) {
        $backup = [IO.Path]::GetFullPath($BackupTo)
        Assert-PrivatePath $backup
        if (Test-Path -LiteralPath $backup) { throw 'Choose a new .p12 file outside the repository.' }
        $password = Read-Host 'Password for the portable signing-key backup (at least 16 characters)' -AsSecureString
        if ($password.Length -lt 16) { throw 'Password too short.' }
        $again = Read-Host 'Repeat the backup password' -AsSecureString
        $env:WCAM_RELEASE_EXPORT_SECRET = [Net.NetworkCredential]::new('', $password).Password
        if ([Net.NetworkCredential]::new('', $again).Password -cne $env:WCAM_RELEASE_EXPORT_SECRET) {
            throw 'The passwords did not match.'
        }
        & $keytool -importkeystore -srckeystore $key -srcstoretype PKCS12 -srcalias $aliasName `
            -srcstorepass:env WCAM_RELEASE_STORE_SECRET -destkeystore $backup -deststoretype PKCS12 `
            -deststorepass:env WCAM_RELEASE_EXPORT_SECRET -destkeypass:env WCAM_RELEASE_EXPORT_SECRET -noprompt
        if ($LASTEXITCODE -ne 0) { throw 'Key backup failed.' }
        'Backed up the private key. Store the .p12 and its password securely in separate places.'
        return
    }
    $sdk = & (Join-Path $PSScriptRoot 'android-tools.ps1') -Tool sdk
    $signer = Get-ChildItem -Path "$sdk\build-tools\*\apksigner.bat" -File |
        Where-Object { $_.Directory.Name -match '^\d+\.\d+\.\d+$' } |
        Sort-Object { [version]$_.Directory.Name } -Descending | Select-Object -First 1
    if (!$signer) { throw 'Install Android SDK Build-Tools.' }
    $dir = Join-Path $root 'android\app\build\outputs\apk\release'
    $metadata = Get-Content -LiteralPath (Join-Path $dir 'output-metadata.json') -Raw -Encoding utf8 | ConvertFrom-Json
    if ($metadata.applicationId -ne 'com.mg.wirelesscam' -or $metadata.variantName -ne 'release' -or
        @($metadata.elements).Count -ne 1 -or $metadata.elements[0].outputFile -ne 'app-release-unsigned.apk') {
        throw 'Build the ordinary unsigned release APK first with tools\build-android.cmd assembleRelease.'
    }
    $inputApk = Join-Path $dir $metadata.elements[0].outputFile
    $version = $metadata.elements[0].versionName
    if ($version -notmatch '^\d+\.\d+\.\d+$') { throw 'Unexpected version name.' }
    if (!$Destination) { $Destination = Join-Path $root 'publish' }
    $Destination = [IO.Path]::GetFullPath($Destination)
    [IO.Directory]::CreateDirectory($Destination) | Out-Null
    $outputApk = Join-Path $Destination "WirelessCam-$version-android.apk"
    if (Test-Path -LiteralPath $outputApk) { throw 'Choose an empty destination to avoid overwriting an existing APK.' }
    $work = Join-Path $dir ('signed-' + [Guid]::NewGuid().ToString('N') + '.apk')
    & $signer.FullName sign --ks $key --ks-key-alias $aliasName --ks-pass env:WCAM_RELEASE_STORE_SECRET `
        --v4-signing-enabled false --out $work $inputApk
    if ($LASTEXITCODE -ne 0) { throw 'Android signing failed.' }
    $env:WCAM_RELEASE_STORE_SECRET = $null
    & $signer.FullName verify --verbose --print-certs $work
    if ($LASTEXITCODE -ne 0) { throw 'Android signature check failed.' }
    & (Join-Path $signer.DirectoryName 'zipalign.exe') -c 4 $work
    if ($LASTEXITCODE -ne 0) { throw 'Android package alignment failed.' }
    [IO.File]::Copy($work, $outputApk, $false)
    "Verified $outputApk"
} finally {
    $env:WCAM_RELEASE_STORE_SECRET = $null
    $env:WCAM_RELEASE_EXPORT_SECRET = $null
    if ($protected -is [Security.SecureString]) { $protected.Dispose() }
}
