# Used by build-pc.cmd: finds the build tools in the Visual Studio installations that are there.
# Prints NAME=value lines:
#   VCVARS  vcvars64.bat of the installation with the newest complete C++ toolset
#   VCVER   that toolset's version (Visual Studio updates can leave the default one half removed)
#   CMAKE   the newest CMake that comes with any of the installations (older ones, like 3.31 and
#           the separately installed 4.2.1, crash while configuring this project's Chinese path)
#   NINJA   the Ninja next to it
# It also removes a CMake cache whose compiler is gone, so the build folder is set up again.
param([string]$BuildDir)
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$roots = @()
if (Test-Path $vswhere) { $roots += & $vswhere -all -products * -prerelease -property installationPath }
foreach ($base in @("$env:ProgramFiles\Microsoft Visual Studio", "${env:ProgramFiles(x86)}\Microsoft Visual Studio")) {
  foreach ($ver in Get-ChildItem $base -Directory -ErrorAction SilentlyContinue) {
    foreach ($ed in Get-ChildItem $ver.FullName -Directory -ErrorAction SilentlyContinue) { $roots += $ed.FullName }
  }
}
$roots = $roots | Sort-Object -Unique

$bestVc = $null; $bestVcVer = $null; $bestCmake = $null; $bestCmakeVer = $null
foreach ($r in $roots) {
  $vcvars = Join-Path $r 'VC\Auxiliary\Build\vcvars64.bat'
  if (Test-Path $vcvars) {
    foreach ($d in Get-ChildItem (Join-Path $r 'VC\Tools\MSVC') -Directory -ErrorAction SilentlyContinue) {
      if ((Test-Path (Join-Path $d.FullName 'bin\Hostx64\x64\cl.exe')) -and $d.Name -match '^\d+(\.\d+)+$') {
        if (-not $bestVcVer -or [version]$d.Name -gt [version]$bestVcVer) { $bestVc = $vcvars; $bestVcVer = $d.Name }
      }
    }
  }
  $cm = Join-Path $r 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
  $nj = Join-Path $r 'Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe'
  if ((Test-Path $cm) -and (Test-Path $nj)) {
    $line = (& $cm --version 2>$null | Select-Object -First 1)
    if ($line -match '(\d+\.\d+\.\d+)') {
      if (-not $bestCmakeVer -or [version]$Matches[1] -gt [version]$bestCmakeVer) {
        $bestCmake = $cm; $bestCmakeVer = $Matches[1]; $bestNinja = $nj
      }
    }
  }
}

if (!$bestCmake) {
  $pathCmake = Get-Command cmake.exe -CommandType Application -ErrorAction SilentlyContinue
  $pathNinja = Get-Command ninja.exe -CommandType Application -ErrorAction SilentlyContinue
  if ($pathCmake -and $pathNinja) { $bestCmake = $pathCmake.Source; $bestNinja = $pathNinja.Source }
}

if ($BuildDir) {
  $cache = Join-Path $BuildDir 'CMakeCache.txt'
  if (Test-Path $cache) {
    foreach ($line in Get-Content $cache -Encoding utf8) {
      if ($line -match '^CMAKE_CXX_COMPILER:\w+=(.+)$') {
        if (-not (Test-Path $Matches[1])) {
          Remove-Item $cache -Force
          [Console]::Error.WriteLine('The C++ compiler of the last build is gone; configuring again.')
        }
        break
      }
    }
  }
}
if ($bestVc) { "VCVARS=$bestVc"; "VCVER=$bestVcVer" }
if ($bestCmake) { "CMAKE=$bestCmake"; "NINJA=$bestNinja" }
