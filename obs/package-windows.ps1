param(
    [Parameter(Mandatory=$true)][ValidatePattern('^[0-9][0-9A-Za-z.+-]{0,126}$')][string]$Version,
    [string]$ObsRoot=''
)
$ErrorActionPreference='Stop'
$root=Split-Path -Parent $PSScriptRoot
Set-Location -LiteralPath $root
$lab=Join-Path $root '.lab'
New-Item -ItemType Directory -Force $lab | Out-Null
if (!$ObsRoot) {
    $release='33.1.0-beta1'
    $name="OBS-Studio-$release-Windows-x64.zip"
    $sha='f06470ee69742eac4f88a5f47f11c2a285d8bc143da7169bd213cc311f5984ea'
    $zip=Join-Path $lab $name
    if (!(Test-Path -LiteralPath $zip) -or (Get-FileHash -LiteralPath $zip).Hash -ine $sha) {
        $pending="$zip.part"
        & curl.exe -fsSL --retry 3 --max-time 240 --proto '=https' --proto-redir '=https' --output $pending "https://github.com/obsproject/obs-studio/releases/download/$release/$name"
        if ($LASTEXITCODE -ne 0) { throw 'Pinned OBS Windows download failed.' }
        if ((Get-FileHash -LiteralPath $pending).Hash -ine $sha) { throw 'Pinned OBS Windows checksum failed.' }
        Move-Item -LiteralPath $pending -Destination $zip -Force
    }
    $runtime=Join-Path $lab ('obs-runtime-'+[guid]::NewGuid())
    Expand-Archive -LiteralPath $zip -DestinationPath $runtime
    $dlls=@(Get-ChildItem -LiteralPath $runtime -Recurse -File -Filter obs.dll | Where-Object { $_.Directory.Name -eq '64bit' -and $_.Directory.Parent.Name -eq 'bin' })
    if ($dlls.Count -ne 1) { throw 'Expected one pinned OBS Windows x64 runtime.' }
    $ObsRoot=$dlls[0].Directory.Parent.Parent.FullName
}
foreach ($test in @('tests\check-powershell51.ps1','tests\check-ipc.ps1')) {
    & powershell.exe -NoProfile -ExecutionPolicy RemoteSigned -File (Join-Path $root $test)
    if ($LASTEXITCODE -ne 0) { throw "Windows test failed: $test" }
}
& powershell.exe -NoProfile -ExecutionPolicy RemoteSigned -File (Join-Path $PSScriptRoot 'check-thumbnails.ps1') -ObsRoot $ObsRoot
if ($LASTEXITCODE -ne 0) { throw 'Native Windows libOBS thumbnail smoke test failed.' }
$env:OBS_TALLY_PACKAGE_DLL=Join-Path $lab 'obs-tally-lan.dll'
$env:OBS_TALLY_PACKAGE_OUT=Join-Path $root "dist\obs-lan-tally-v$Version-windows-x64.zip"
@'
import os, pathlib, zipfile
source=pathlib.Path(os.environ["OBS_TALLY_PACKAGE_DLL"])
output=pathlib.Path(os.environ["OBS_TALLY_PACKAGE_OUT"])
output.parent.mkdir(exist_ok=True)
with zipfile.ZipFile(output,"w",compression=zipfile.ZIP_DEFLATED,compresslevel=9) as archive:
    archive.write(source,"obs-tally-lan/bin/64bit/obs-tally-lan.dll")
    for notice in ("LICENSE", "THIRD-PARTY-NOTICES.md", "RUST-STDLIB-COPYRIGHT.html"):
        archive.write(pathlib.Path.cwd()/notice, notice)
    archive.writestr("INSTALAR.txt", "Cierra OBS. Copia la carpeta obs-tally-lan del ZIP a %ProgramData%\\obs-studio\\plugins.\nAbre OBS Studio 33.1.0-beta1 x64. En Herramientas, abre OBS Tally LAN.\n")
'@ | & python.exe -
if ($LASTEXITCODE -ne 0) { throw 'Unable to package Windows plugin.' }
