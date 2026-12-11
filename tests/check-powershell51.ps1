$ErrorActionPreference = 'Stop'
if ($PSVersionTable.PSEdition -ne 'Desktop' -or $PSVersionTable.PSVersion.Major -ne 5 -or $PSVersionTable.PSVersion.Minor -ne 1) {
    throw 'Run the parser test with Windows PowerShell 5.1 (powershell.exe), not pwsh.'
}
$obs = Join-Path (Split-Path -Parent $PSScriptRoot) 'obs'
$files = Get-ChildItem -LiteralPath $obs -Filter '*.ps1' -File
foreach ($file in $files) {
    $tokens = $null
    $errors = $null
    $ast = [System.Management.Automation.Language.Parser]::ParseFile($file.FullName, [ref]$tokens, [ref]$errors)
    if ($errors.Count) { throw ($errors | ForEach-Object { "$($file.Name): $($_.Message)" } | Out-String) }
    if ($file.Name -eq 'try-portable.ps1') {
        $actual = @($ast.ParamBlock.Parameters | ForEach-Object { $_.Name.VariablePath.UserPath })
        if (($actual -join ',') -ne 'ObsRoot,Instance,ValidateOnly') { throw "Unexpected launcher parameters: $actual" }
    }
    "PowerShell $($PSVersionTable.PSVersion): parsed $($file.Name)"
}
