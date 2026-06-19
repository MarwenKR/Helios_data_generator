# Launch the weed dataset generator with HELIOS_BUILD set so that Helios can
# resolve its plugin assets (plant textures, spectral libraries) no matter what
# the current directory is. All arguments are forwarded to the engine.
#
#   ./run.ps1 --config config/default.cfg --out dataset --samples 1
#   ./run.ps1 --config config/default.cfg --out runs/train --samples 500
$ErrorActionPreference = "Stop"
$proj = $PSScriptRoot

$exe = Join-Path $proj "build\weed_dataset_generator.exe"
if (-not (Test-Path $exe)) { $exe = Join-Path $proj "build\Release\weed_dataset_generator.exe" }
if (-not (Test-Path $exe)) {
    Write-Error "Engine not built. Configure & build first (see README.md)."
    exit 1
}

# HELIOS_BUILD must point at the build directory that contains 'plugins/'.
$buildDir = Split-Path $exe -Parent
if (-not (Test-Path (Join-Path $buildDir "plugins"))) { $buildDir = Split-Path $buildDir -Parent }
$env:HELIOS_BUILD = $buildDir

& $exe @args
exit $LASTEXITCODE
