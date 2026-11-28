<#
.SYNOPSIS
    Builds the dai release package (zip + SHA-256) from an already-built tree.

.DESCRIPTION
    Installs the Debug and Release builds of <BuildDir> into one staging folder,
    checks that the package contains exactly the documented files, and writes
    dai-<version>-windows-x64.zip and its .sha256 next to it.

    Prerequisite: both configurations are built, e.g.
        cmake --build --preset debug --parallel
        cmake --build --preset release --parallel

.EXAMPLE
    pwsh packaging/package.ps1 -BuildDir build/vs2022-x64 -OutDir dist
#>
param(
    [Parameter(Mandatory = $true)] [string] $BuildDir,
    [Parameter(Mandatory = $true)] [string] $OutDir,
    [string] $CMake = "cmake"
)
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot

$versionHeader = Get-Content (Join-Path $root "library/include/dai/Version.h") -Raw
if ($versionHeader -notmatch 'kVersionString = "([^"]+)"') { throw "kVersionString not found in Version.h" }
$version = $Matches[1]
$name = "dai-$version-windows-x64"

New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
$OutDir = (Resolve-Path $OutDir).Path
$staging = Join-Path $OutDir $name
if (Test-Path $staging) { Remove-Item -Recurse -Force $staging }

foreach ($config in "Debug", "Release") {
    & $CMake --install $BuildDir --config $config --prefix $staging | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "cmake --install ($config) failed; is $config built?" }
}

# ---- exactly the documented contents
$required = @(
    "README.md", "BUILDINFO.txt",
    "include/dai/dai.h", "include/dai/Version.h", "include/dai/BuildConfig.h", "include/dai/AcquisitionSession.h",
    "include/dai/common/Result.h",
    "lib/dai.lib", "lib/daid.lib",
    "lib/cmake/dai/daiConfig.cmake", "lib/cmake/dai/daiConfigVersion.cmake", "lib/cmake/dai/daiTargets.cmake",
    "lib/cmake/dai/daiTargets-debug.cmake", "lib/cmake/dai/daiTargets-release.cmake"
)
foreach ($file in $required) {
    if (-not (Test-Path (Join-Path $staging $file))) { throw "package is missing $file" }
}
$headers = @(Get-ChildItem -Recurse -File (Join-Path $staging "include") -Filter *.h)
if ($headers.Count -ne 27) { throw "expected 27 public headers, found $($headers.Count)" }
$forbidden = Get-ChildItem -Recurse -File $staging | Where-Object {
    $_.Name -in @("SystemError.h", "Win32Support.h", "TestHarness.h", "TestTargetLayout.h", "TestStructures.h", "TestLayouts.h") -or
    $_.FullName -match '\\(src|tests|testing)\\'
}
if ($forbidden) { throw "package contains private or test files: $($forbidden.FullName -join ', ')" }
$windowsInclude = Select-String -Path ($headers.FullName) -Pattern '#include <windows.h>'
if ($windowsInclude) { throw "a public header includes <windows.h>: $($windowsInclude.Path -join ', ')" }

# ---- zip + checksum
$zip = Join-Path $OutDir "$name.zip"
if (Test-Path $zip) { Remove-Item -Force $zip }
Compress-Archive -Path $staging -DestinationPath $zip
$hash = (Get-FileHash -Algorithm SHA256 $zip).Hash.ToLowerInvariant()
Set-Content -Path "$zip.sha256" -Value "$hash  $name.zip" -Encoding ascii

$files = @(Get-ChildItem -Recurse -File $staging)
Write-Host "Package:  $zip"
Write-Host "SHA-256:  $hash"
Write-Host "Contents: $($files.Count) files ($($headers.Count) headers, dai.lib, daid.lib, CMake package config)"
