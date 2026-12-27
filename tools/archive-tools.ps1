# When CMake launches Windows PowerShell from a different shell, module paths
# may point at PowerShell 7. Use the built-in .NET implementations in both.
Add-Type -AssemblyName System.IO.Compression.FileSystem
function Get-WirelessCamSha256([string]$File) {
    $hash = [Security.Cryptography.SHA256]::Create()
    $stream = $null
    try {
        # Avoid thousands of tiny remote reads when the checkout lives on a slow drive.
        $stream = [IO.FileStream]::new($File, [IO.FileMode]::Open, [IO.FileAccess]::Read,
            [IO.FileShare]::Read, 1MB, [IO.FileOptions]::SequentialScan)
        return [BitConverter]::ToString($hash.ComputeHash($stream)).Replace('-', '')
    } finally {
        if ($stream) { $stream.Dispose() }
        $hash.Dispose()
    }
}
