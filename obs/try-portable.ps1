param([string]$ObsRoot=(Join-Path $env:ProgramFiles 'obs-studio'),[ValidatePattern('^[a-z0-9-]{1,24}
$ErrorActionPreference='Stop'
$root=Split-Path -Parent $PSScriptRoot
$base=if($Instance -eq 'default'){Join-Path $root '.lab\obs-portable'}else{Join-Path $root ".lab\obs-portable-$Instance"}
$exe=Join-Path $base 'bin\64bit\obs64.exe'
$plugin=Join-Path $root '.lab\obs-tally-lan.dll'
if(!(Test-Path -LiteralPath $plugin)){throw 'Build the plugin first.'}
if(Get-Process obs64 -ErrorAction SilentlyContinue | Where-Object {$_.Path -eq $exe}){throw 'The separate portable OBS is already running.'}
if(!(Test-Path -LiteralPath $exe)){
  & robocopy.exe $ObsRoot $base /E /NFL /NDL /NJH /NJS /NP /R:1 /W:1 | Out-Null
  if($LASTEXITCODE -gt 7){throw "Portable copy failed: $LASTEXITCODE"}
}
$marker=Join-Path $base 'portable_mode.txt'
if(!(Test-Path -LiteralPath $marker)){New-Item -ItemType File $marker|Out-Null}
Copy-Item -LiteralPath $plugin -Destination (Join-Path $base 'obs-plugins\64bit') -Force
$proc=Start-Process -FilePath $exe -ArgumentList '--portable','--multi','--disable-shutdown-check' -WorkingDirectory (Split-Path -Parent $exe) -PassThru
"Separate OBS Tally PID $($proc.Id)"
)][string]$Instance='default')
$ErrorActionPreference='Stop'
$root=Split-Path -Parent $PSScriptRoot
$base=if($Instance -eq 'default'){Join-Path $root '.lab\obs-portable'}else{Join-Path $root ".lab\obs-portable-$Instance"}
$exe=Join-Path $base 'bin\64bit\obs64.exe'
$plugin=Join-Path $root '.lab\obs-tally-lan.dll'
if(!(Test-Path -LiteralPath $plugin)){throw 'Build the plugin first.'}
if(Get-Process obs64 -ErrorAction SilentlyContinue | Where-Object {$_.Path -eq $exe}){throw 'The separate portable OBS is already running.'}
if(!(Test-Path -LiteralPath $exe)){
  & robocopy.exe $ObsRoot $base /E /NFL /NDL /NJH /NJS /NP /R:1 /W:1 | Out-Null
  if($LASTEXITCODE -gt 7){throw "Portable copy failed: $LASTEXITCODE"}
}
$marker=Join-Path $base 'portable_mode.txt'
if(!(Test-Path -LiteralPath $marker)){New-Item -ItemType File $marker|Out-Null}
Copy-Item -LiteralPath $plugin -Destination (Join-Path $base 'obs-plugins\64bit') -Force
$proc=Start-Process -FilePath $exe -ArgumentList '--portable','--multi','--disable-shutdown-check' -WorkingDirectory (Split-Path -Parent $exe) -PassThru
"Separate OBS Tally PID $($proc.Id)"
