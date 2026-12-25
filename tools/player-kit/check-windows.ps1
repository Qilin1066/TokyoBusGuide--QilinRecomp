# Checks the Windows download as a player gets it (CI, on Windows, under
# Windows PowerShell 5.1):
#   powershell -File tools/player-kit/check-windows.ps1 -Zip <download.zip> -Place <empty folder>
#
# Unpacks it into a folder whose name has spaces, brackets and letters
# outside the ANSI code page, then: the layout and kit\files.txt (both
# ways); its own qilin.exe answers the identify contract for a file in a
# folder named that way; and its own compiler builds the game as the
# launcher does (build.cpp: build-flags.txt's flags, $kit as ..\kit from
# work\, -march=native), with link_check.cpp standing in for the lifted
# code, and the game starts and stops at its usage.
param([Parameter(Mandatory)][string]$Zip, [Parameter(Mandatory)][string]$Place)
$ErrorActionPreference = "Stop"
$here = $PSScriptRoot
function Fail([string]$why) { throw "check-windows: $why" }

$place = Join-Path $Place ("Kit [check] " + [char]0x00e9 + [char]0x0142)
Add-Type -AssemblyName System.IO.Compression.FileSystem
if (-not [System.IO.File]::Exists($Zip)) { Fail "no $Zip" }
[System.IO.Compression.ZipFile]::ExtractToDirectory($Zip, $place)   # not Expand-Archive: its destination is a wildcard pattern
$top = (Get-Item -LiteralPath (Join-Path $place "TokyoBusGuide--QilinRecomp")).FullName   # (as FullName spells it: files.txt's paths are cut from those)
$kit = Join-Path $top "kit"

# The layout.
foreach ($f in @("Play Tokyo Bus Guide.exe", "README.txt", "recomplauncher.json", "kit\qilin.exe", "kit\game.txt",
                 "kit\games\tokyobus1.txt", "kit\games\tokyobus2.txt", "kit\build-flags.txt", "kit\files.txt", "kit\VERSION",
                 "kit\lib\libtokyobus_kit.a", "kit\lib\libtokyobus_libs.a", "kit\lib\icon.o",
                 "kit\include\qilin\rt\ee.hpp", "kit\include\qilin\rt\vu.hpp", "kit\toolchain\bin\x86_64-w64-mingw32-clang++.exe",
                 "LICENSES\TokyoBusGuide--QilinRecomp\LICENSE.txt", "LICENSES\SDL3\LICENSE.txt", "LICENSES\Dear ImGui\LICENSE.txt",
                 "LICENSES\Vulkan-Headers\LICENSES\Apache-2.0.txt", "LICENSES\Vulkan-Headers\LICENSES\MIT.txt",
                 "LICENSES\volk\LICENSE.md", "LICENSES\FreeType\FTL.TXT", "LICENSES\llvm-mingw\LLVM-LICENSE.TXT")) {
    if (-not [System.IO.File]::Exists((Join-Path $top $f))) { Fail "missing: $f" }
}
$game = [System.IO.File]::ReadAllLines((Join-Path $kit "game.txt"))
foreach ($line in @("game=tokyobus", "games=tokyobus1; tokyobus2", "input=file", "compiler=toolchain/bin/x86_64-w64-mingw32-clang++.exe")) {
    if ($game -notcontains $line) { Fail "game.txt has no line $line" }
}
if ([System.IO.File]::ReadAllLines((Join-Path $kit "games\tokyobus1.txt")) -notcontains "exe=tokyobus_tbg1.exe") { Fail "games\tokyobus1.txt has no line exe=tokyobus_tbg1.exe" }
# files.txt names every file, and only those.
$listed = @([System.IO.File]::ReadAllLines((Join-Path $kit "files.txt")) | Where-Object { $_ } | Sort-Object)
$present = @(Get-ChildItem -LiteralPath $top -Recurse -File | ForEach-Object { $_.FullName.Substring($top.Length + 1).Replace('\', '/') } | Sort-Object)
$difference = Compare-Object $listed $present
if ($difference) { $difference | Format-Table | Out-String | Write-Host; Fail "kit\files.txt doesn't match the files" }
Write-Host "layout: ok ($($listed.Count) files)"

# The recompiler: a file that isn't a disc, in a folder named outside the
# ANSI code page, answered as the identify contract's JSON (exit 2).
$qilin = Join-Path $kit "qilin.exe"
& $qilin --version
if ($LASTEXITCODE -ne 0) { Fail "qilin --version failed" }
$discs = Join-Path $place ("Discs " + [char]0x0142)
New-Item -ItemType Directory -Path $discs | Out-Null
$standin = Join-Path $discs "standin.bin"
[System.IO.File]::WriteAllBytes($standin, [byte[]](9, 0))
$answer = (& $qilin identify $standin --json) -join "`n"
$code = $LASTEXITCODE
Write-Host $answer
if ($code -ne 2 -or $answer -notmatch '"ok": false') { Fail "qilin identify said $code" }
Write-Host "recompiler: ok"

# The game's build, as the launcher does it, in work\.
$work = Join-Path $top "work"
New-Item -ItemType Directory -Path (Join-Path $work "gen"), (Join-Path $work "obj") | Out-Null
Copy-Item -LiteralPath (Join-Path $here "link_check.cpp") -Destination (Join-Path $work "gen\link_check.cpp")
# (The game key as `qilin lift` writes it: link_check.cpp defines none.)
$key = [System.IO.File]::ReadAllText((Join-Path $here "..\..\recomp\src\game_key.cpp.in")).Replace("@QILIN_GAME_KEY@", "tbg1")
[System.IO.File]::WriteAllText((Join-Path $work "gen\game_key.cpp"), $key)
$flags = @{}
foreach ($line in [System.IO.File]::ReadAllLines((Join-Path $kit "build-flags.txt"))) {
    if ($line -match '^\s*([A-Za-z0-9_.]+)\s*=\s*(.*)$') { $flags[$Matches[1]] = $Matches[2] }
}
function Split-Flags([string]$name) {
    if (-not $flags.ContainsKey($name)) { return @() }
    return @($flags[$name] -split '\s+' | Where-Object { $_ } | ForEach-Object { $_.Replace('$kit', '../kit') })
}
$native = if ($flags.ContainsKey("native")) { Split-Flags "native" } else { @("-march=native") }
$compiler = Join-Path $kit "toolchain\bin\x86_64-w64-mingw32-clang++.exe"
function Invoke-Compiler([string[]]$arguments) {
    $info = New-Object System.Diagnostics.ProcessStartInfo
    $info.FileName = $compiler
    $info.Arguments = ($arguments | ForEach-Object { if ($_ -match '\s') { "`"$_`"" } else { $_ } }) -join " "
    $info.WorkingDirectory = $work
    $info.UseShellExecute = $false
    Write-Host "> clang++ $($info.Arguments)"
    $process = [System.Diagnostics.Process]::Start($info)
    $process.WaitForExit()
    if ($process.ExitCode -ne 0) { Fail "the compiler said $($process.ExitCode)" }
}
foreach ($name in @("link_check", "game_key")) {
    Invoke-Compiler (@(Split-Flags "cxxflags") + $native + @("-Igen", "-c", "gen/$name.cpp", "-o", "obj/$name.o"))
}
Invoke-Compiler (@(Split-Flags "ldflags") + @("-o", "obj/tokyobus_tbg1.exe", "obj/link_check.o", "obj/game_key.o") + @(Split-Flags "libs"))
$built = Get-Item -LiteralPath (Join-Path $work "obj\tokyobus_tbg1.exe")
if ($built.Length -lt 1MB) { Fail "tokyobus_tbg1.exe is too small: $($built.Length) bytes" }
Write-Host "Built $($built.FullName), $($built.Length) bytes"

# Started with no disc, it stops at once with its usage (exit 2,
# tokyobus/src/main.cpp), having loaded every library it links.
$info = New-Object System.Diagnostics.ProcessStartInfo
$info.FileName = $built.FullName
$info.WorkingDirectory = $top
$info.UseShellExecute = $false
$info.RedirectStandardError = $true
$info.RedirectStandardOutput = $true
$process = [System.Diagnostics.Process]::Start($info)
$stderr = $process.StandardError.ReadToEndAsync()
$stdout = $process.StandardOutput.ReadToEndAsync()
if (-not $process.WaitForExit(60000)) { $process.Kill(); Fail "the stand-in game didn't stop" }
Write-Host $stdout.Result $stderr.Result
if ($process.ExitCode -ne 2 -or $stderr.Result -notmatch "usage: ") { Fail "the stand-in game ended with $($process.ExitCode), not its usage" }
Write-Host "check-windows: the download is good"
