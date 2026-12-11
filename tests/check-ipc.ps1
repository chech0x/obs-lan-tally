$ErrorActionPreference='Stop'
$root=Split-Path -Parent $PSScriptRoot
Set-Location -LiteralPath $root
$lab=Join-Path $root '.lab'
New-Item -ItemType Directory -Force $lab|Out-Null
$vs=Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\2022\BuildTools\Common7\Tools\Launch-VsDevShell.ps1'
& $vs -Arch amd64 -HostArch amd64 -SkipAutomaticLocation | Out-Null
Push-Location $lab
try{
  & cl.exe /nologo /utf-8 /std:c11 /O2 /MD "/I$root\obs" "$root\tests\ipc_fixture.c" "$root\obs\tally-ipc.c" ws2_32.lib iphlpapi.lib bcrypt.lib advapi32.lib /link /OUT:ipc-fixture.exe
  if($LASTEXITCODE -ne 0){exit $LASTEXITCODE}
  & python.exe -B "$root\tests\verify_ipc.py" "$lab\ipc-fixture.exe"
  exit $LASTEXITCODE
}finally{Pop-Location}
