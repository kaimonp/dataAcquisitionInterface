<#
.SYNOPSIS
    Verifies a dai release zip the way a consumer would use it.

.DESCRIPTION
    Extracts the zip into a fresh folder, then builds and runs
    packaging/consumer-check (an independent application that only uses
    find_package(dai)) in Debug and Release against the extracted package.
    Optionally checks the zip against its .sha256 file first.

.EXAMPLE
    pwsh packaging/verify-package.ps1 -Zip dist/dai-1.0.0-windows-x64.zip -WorkDir $env:TEMP/dai-verify

.EXAMPLE
    # CMake from a different Visual Studio installation than the one to build with
    pwsh packaging/verify-package.ps1 -Zip dist/dai-1.0.0-windows-x64.zip -WorkDir $env:TEMP/dai-verify `
        -CMake "C:/Program Files (x86)/Microsoft Visual Studio/18/BuildTools/Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/cmake.exe" `
        -GeneratorInstance "C:/Program Files/Microsoft Visual Studio/2022/Community"
#>
param(
    [Parameter(Mandatory = $true)] [string] $Zip,
    [Parameter(Mandatory = $true)] [string] $WorkDir,
    [string] $CMake = "cmake",
    # Optional MSVC toolset for the consumer, e.g. "v143,version=14.44"
    [string] $Toolset = "",
    # Optional Visual Studio installation for the "Visual Studio 17 2022"
    # generator (CMAKE_GENERATOR_INSTANCE). Needed when several Visual Studio
    # installations are present and CMake would otherwise pick the wrong one,
    # e.g. the one CMake itself came with.
    [string] $GeneratorInstance = ""
)
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$Zip = (Resolve-Path $Zip).Path

$checksum = "$Zip.sha256"
if (Test-Path $checksum) {
    $expected = ((Get-Content $checksum -Raw).Trim() -split '\s+')[0]
    $actual = (Get-FileHash -Algorithm SHA256 $Zip).Hash.ToLowerInvariant()
    if ($expected -ne $actual) { throw "checksum mismatch: expected $expected, got $actual" }
    Write-Host "checksum OK ($actual)"
}

if (Test-Path $WorkDir) { Remove-Item -Recurse -Force $WorkDir }
New-Item -ItemType Directory -Force -Path $WorkDir | Out-Null
$WorkDir = (Resolve-Path $WorkDir).Path
Expand-Archive -Path $Zip -DestinationPath (Join-Path $WorkDir "package")
$package = (Get-ChildItem (Join-Path $WorkDir "package") -Directory | Select-Object -First 1).FullName
Write-Host "extracted to $package"

$build = Join-Path $WorkDir "consumer-build"
$toolsetArgs = @()
if ($Toolset) { $toolsetArgs = @("-T", $Toolset) }
if ($GeneratorInstance) {
    if (-not (Test-Path $GeneratorInstance)) { throw "GeneratorInstance not found: $GeneratorInstance" }
    $toolsetArgs += "-DCMAKE_GENERATOR_INSTANCE=$($GeneratorInstance -replace '\\', '/')"
}
& $CMake -S (Join-Path $root "packaging/consumer-check") -B $build -G "Visual Studio 17 2022" -A x64 @toolsetArgs "-DCMAKE_PREFIX_PATH=$package"
if ($LASTEXITCODE -ne 0) { throw "consumer configure failed" }
foreach ($config in "Debug", "Release") {
    & $CMake --build $build --config $config
    if ($LASTEXITCODE -ne 0) { throw "consumer build ($config) failed" }
    Write-Host "---- consumer check ($config)"
    & (Join-Path $build "$config/dai_consumer_check.exe")
    if ($LASTEXITCODE -ne 0) { throw "consumer check ($config) failed with exit code $LASTEXITCODE" }
}
Write-Host "package verified: Debug and Release consumers built and passed"
