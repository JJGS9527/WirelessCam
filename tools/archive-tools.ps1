# When CMake launches Windows PowerShell from a different shell, module paths
# may point at PowerShell 7. Use the built-in .NET implementations in both.
Add-Type -AssemblyName System.IO.Compression.FileSystem
function Get-WirelessCamSha256([string]$File) {
    $hash = [Security.Cryptography.SHA256]::Create()
    $stream = $null
    try {
        $stream = [IO.File]::OpenRead($File)
        return [BitConverter]::ToString($hash.ComputeHash($stream)).Replace('-', '')
    } finally {
        if ($stream) { $stream.Dispose() }
        $hash.Dispose()
    }
}
