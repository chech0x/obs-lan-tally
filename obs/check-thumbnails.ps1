param([string]$ObsRoot=(Join-Path $env:ProgramFiles 'obs-studio'))
$ErrorActionPreference='Stop'
$root=Split-Path -Parent $PSScriptRoot
& (Join-Path $PSScriptRoot 'build-windows.ps1') -ObsRoot $ObsRoot -TestThumbnails
if($LASTEXITCODE -ne 0){exit $LASTEXITCODE}
$obs=Join-Path $ObsRoot 'bin\64bit'
$env:Path="$obs;$env:Path"
& python.exe -B (Join-Path $root 'tests\verify_native_thumbs.py') $root $obs
exit $LASTEXITCODE
