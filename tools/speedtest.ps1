# Download speed without changing the phone, passing tokens on the command line or writing media.
[CmdletBinding()]
param([string]$Name = 'test100.bin', [string]$Phone = $env:WCAM_PHONE,
      [ValidateRange(1,65535)][int]$Port = 47802)
$ErrorActionPreference = 'Stop'
if (!$Phone) {
    $Phone = (Get-Content -LiteralPath (Join-Path $PSScriptRoot '.wcam_phone.txt') -Encoding utf8 -Raw).Trim()
}
$address = $null
if (![Net.IPAddress]::TryParse($Phone, [ref]$address) -or
    $address.AddressFamily -ne [Net.Sockets.AddressFamily]::InterNetwork -or
    $address.ToString() -ne $Phone) { throw 'Specify the phone IPv4 address.' }
if (!$Name -or $Name -match '[/\\:\x00-\x1f]' -or $Name -in '.', '..') { throw 'Expected a filename only.' }
$tokens = Get-Content -LiteralPath (Join-Path $PSScriptRoot '.wcam_tokens.json') -Raw -Encoding utf8 | ConvertFrom-Json
$entry = $tokens.PSObject.Properties[$Phone]
if (!$entry -or !$entry.Value) { throw 'Pair this address with wcam_client.py first.' }
$url = 'http://' + $Phone + ':' + $Port + '/files/' + [Uri]::EscapeDataString($Name)
$request = [Net.HttpWebRequest]::CreateHttp($url)
$request.Proxy = $null
$request.AllowAutoRedirect = $false
$request.Timeout = 30000
$request.ReadWriteTimeout = 30000
$request.Headers.Add('X-Wcam-Token', $entry.Value)
$watch = [Diagnostics.Stopwatch]::StartNew()
$response = $request.GetResponse()
try {
    if ([int]$response.StatusCode -ne 200) { throw 'Expected a direct HTTP 200 response.' }
    $buffer = [byte[]]::new(262144)
    $stream = $response.GetResponseStream()
    $total = [long]0
    while (($n = $stream.Read($buffer, 0, $buffer.Length)) -gt 0) { $total += $n }
    if ($response.ContentLength -ge 0 -and $total -ne $response.ContentLength) { throw 'Incomplete download.' }
} finally {
    $response.Dispose()
    $watch.Stop()
}
$sec = [Math]::Max($watch.Elapsed.TotalSeconds, 0.001)
$summary = 'downloaded {0:N1} MB in {1:N1} s = {2:N1} MB/s' -f ($total / 1e6), $sec, ($total / 1e6 / $sec)
$summary | Out-File -Encoding utf8 -LiteralPath (Join-Path $PSScriptRoot 'speedtest.log')
$summary
