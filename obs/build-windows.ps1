param([string]$ObsRoot=(Join-Path $env:ProgramFiles 'obs-studio'),[switch]$TestThumbnails)
$ErrorActionPreference='Stop'
$root=Split-Path -Parent $PSScriptRoot
Set-Location -LiteralPath $root
$lab=Join-Path $root '.lab'
New-Item -ItemType Directory -Force $lab|Out-Null
$version='33.1.0-beta1'
$top="obs-studio-$version-sources"
$checksum='61919cfcc5866bda225aa756ab3f75585a719538f19a1bbd0ccb9b287073d588'
$archive=Join-Path $lab "OBS-Studio-$version-Sources.tar.gz"
$sdk=Join-Path $lab "$top\libobs"
$front=Join-Path $lab "$top\frontend\api"
if(!(Test-Path (Join-Path $sdk 'obs.h')) -or !(Test-Path (Join-Path $front 'obs-frontend-api.h'))){
  if(!(Test-Path -LiteralPath $archive)){
    $local=Join-Path $HOME "obs-lan-interpreter\.obs-lab\OBS-Studio-$version-Sources.tar.gz"
    if(Test-Path -LiteralPath $local){Copy-Item -LiteralPath $local -Destination $archive}
    else{
      & curl.exe -fsSL --max-time 120 -o $archive "https://github.com/obsproject/obs-studio/releases/download/$version/OBS-Studio-$version-Sources.tar.gz"
      if($LASTEXITCODE -ne 0){throw 'OBS sources download failed'}
    }
  }
  if((Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash -ine $checksum){throw 'OBS source checksum mismatch'}
  & tar.exe -xzf $archive -C $lab "$top/frontend/api" "$top/libobs"
  if($LASTEXITCODE -ne 0){throw 'Missing OBS sources'}
}
$obs=Join-Path $ObsRoot 'bin\64bit'
if(!(Test-Path (Join-Path $obs 'obs-frontend-api.dll'))){throw 'Install OBS Studio 33.1.0-beta1 x64.'}
$vs=Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\2022\BuildTools\Common7\Tools\Launch-VsDevShell.ps1'
& $vs -Arch amd64 -HostArch amd64 -SkipAutomaticLocation|Out-Null
if(-not (Get-Command cargo.exe -ErrorAction SilentlyContinue)){
  $tc=Join-Path $HOME 'obs-lan-interpreter\.toolchain'
  if(!(Test-Path (Join-Path $tc 'cargo\bin\cargo.exe'))){throw 'Install Rust with the MSVC toolchain.'}
  $env:RUSTUP_HOME=Join-Path $tc 'rustup'
  $env:CARGO_HOME=Join-Path $root '.cargo-home'
  $env:Path="$(Join-Path $tc 'cargo\bin');$env:Path"
}
cargo.exe build --release --locked
if ($LASTEXITCODE -ne 0){throw 'Rust build failed'}
Push-Location $lab
try{
  foreach($dll in @('obs','obs-frontend-api')){
    $exp=& dumpbin.exe /exports (Join-Path $obs "$dll.dll")
    $names=$exp|ForEach-Object{if ($_ -match '^\s+\d+\s+[0-9A-Fa-f]+\s+[0-9A-Fa-f]+\s+([A-Za-z_][A-Za-z0-9_]*)(?:\s*=\s*.*)?\s*$'){$Matches[1]}}
    if(!$names){throw "Could not read imports for $dll"}
    @("LIBRARY $dll.dll",'EXPORTS')+$names|Set-Content "$dll.def" -Encoding ASCII
    & lib.exe /nologo "/def:$dll.def" /machine:x64 "/out:$dll.lib"
    if($LASTEXITCODE -ne 0){throw "Unable to build $dll.lib"}
  }
  $native=Join-Path $root 'target\release\obs_tally_lan.lib'
  & cl.exe /nologo /std:c11 /utf-8 /MD /O2 /LD "/I$sdk" "/I$front" "/I$PSScriptRoot" (Join-Path $root 'obs\plugin.c') (Join-Path $root 'obs\tally-ipc.c') obs.lib obs-frontend-api.lib $native user32.lib gdi32.lib ws2_32.lib advapi32.lib iphlpapi.lib bcrypt.lib userenv.lib ntdll.lib kernel32.lib winmm.lib ole32.lib /link /OUT:obs-tally-lan.dll
  if($LASTEXITCODE -ne 0){throw 'OBS Tally plugin compile failed'}
  if($TestThumbnails){
    & cl.exe /nologo /std:c11 /utf-8 /MD /O2 "/I$sdk" "/I$front" "/I$PSScriptRoot" (Join-Path $root 'tests\thumbs_fixture.c') (Join-Path $root 'obs\tally-ipc.c') obs.lib obs-frontend-api.lib $native user32.lib gdi32.lib ws2_32.lib advapi32.lib iphlpapi.lib bcrypt.lib userenv.lib ntdll.lib kernel32.lib winmm.lib ole32.lib /link /OUT:thumbs-fixture.exe
    if($LASTEXITCODE -ne 0){throw 'OBS Tally synthetic smoke fixture compile failed'}
  }
}finally{Pop-Location}
"Built $(Join-Path $lab 'obs-tally-lan.dll')"
