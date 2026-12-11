$ErrorActionPreference='Stop'
$locator=Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
if (!(Test-Path -LiteralPath $locator)) { throw 'Visual Studio Installer (vswhere.exe) not found.' }
$install=& $locator -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if ($LASTEXITCODE -ne 0 -or !$install) { throw 'MSVC x64 build tools not found in a Visual Studio installation.' }
$devShell=Join-Path $install 'Common7\Tools\Launch-VsDevShell.ps1'
if (!(Test-Path -LiteralPath $devShell)) { throw 'Visual Studio developer shell not found.' }
$devShell
