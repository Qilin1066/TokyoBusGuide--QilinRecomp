# Parse the scripts players start (through their .bat files) on every machine with PowerShell, without game files:
# a syntax error in one is otherwise found by a player. They must be ASCII too: Windows PowerShell 5.1 reads a file
# without a byte order mark in the ANSI code page, so one non-ASCII character (a dash, a quote) can break a string
# there that parses everywhere else. The .bat files likewise (cmd.exe reads them in the console's code page).
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
foreach ($relative in @("tools/build-tokyobus.ps1", "tools/analyse-game.ps1", "tools/check/run_smoke.ps1",
                        "tools/tests/powershell_syntax_test.ps1")) {
    $path = Join-Path $root $relative
    $tokens = $null
    $parseErrors = $null
    $null = [System.Management.Automation.Language.Parser]::ParseFile($path, [ref]$tokens, [ref]$parseErrors)
    if ($parseErrors.Count) {
        throw "${relative}: $($parseErrors | Out-String)"
    }
    Write-Host "Parsed $relative"
}
foreach ($relative in @("tools/build-tokyobus.ps1", "tools/analyse-game.ps1", "tools/check/run_smoke.ps1",
                        "tools/tests/powershell_syntax_test.ps1", "Play Tokyo Bus Guide.bat",
                        "Update Tokyo Bus Guide.bat", "Analyse game.bat")) {
    $bytes = [System.IO.File]::ReadAllBytes((Join-Path $root $relative))
    for ($i = 0; $i -lt $bytes.Length; $i++) {
        if ($bytes[$i] -gt 127) {
            $line = 1
            for ($j = 0; $j -lt $i; $j++) { if ($bytes[$j] -eq 10) { $line++ } }
            throw "${relative}: line ${line} has a non-ASCII byte (0x$('{0:X2}' -f $bytes[$i])); keep it ASCII for Windows PowerShell 5.1"
        }
    }
    Write-Host "ASCII $relative"
}
