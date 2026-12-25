# Builds Tokyo Bus Guide or Tokyo Bus Guide 2 in one go from the source, as the other Qilin recomps' build scripts
# do: configures (the first time), recompiles your disc's program to C++ (qilin lift: the EE's code; qilin vu: the
# VU microprograms) and builds the game from it. Run it again after a `git pull`: only what changed is rebuilt.
#
#   powershell -ExecutionPolicy Bypass -File tools\build-tokyobus.ps1 [-Disc <path.iso>] [-Run] [-Pull] [-Play]
#                [-ChooseDisc] [-Compiler auto|clang|msvc] [-Unchecked]
#
# On Windows, "Play Tokyo Bus Guide.bat" and "Update Tokyo Bus Guide.bat" in the project folder run this for you:
# Play starts the game played last (building it first if it isn't built), Update gets the latest code from GitHub
# (-Pull), rebuilds what changed and starts it.
#
# -Disc is your disc image (.iso) of either game: SLPM-65032 (Tokyo Bus Guide, SuperLite 2000 Vol. 5) or SLPM-65982
# (Tokyo Bus Guide 2, SuperLite 2000 Vol. 41). `qilin identify` says which it is, and the game is built as
# tokyobus_tbg1 or tokyobus_tbg2 (each remembers its disc: build-game\disc-tbg1.txt, disc-tbg2.txt). With no -Disc it
# uses the one played last (build-game\last-game.txt), else asks with a file picker; -ChooseDisc asks anyway (to set
# up the other game). -Run starts the game after; -Pull fetches the latest code first; -Play starts it straight away
# if it's already built.
#
# It needs Visual Studio 2022 17.10 or newer (with "Desktop development with C++") and finds its CMake itself, from any
# window. With Visual Studio's "C++ Clang Compiler for Windows" (Clang 19 or newer) installed, or LLVM's own
# installer, a new build uses it (clang-cl, through Ninja); -Compiler msvc or clang says which. A build folder made
# with one compiler stays with it: to change, delete build-game and build again.
#
# -Unchecked takes another version of either disc (its program isn't the one this project describes: identify
# says so), unchecked, as Ridge Racer 7's recompiler takes other releases: the recompiler finds what it needs by itself
# (its control flow, and tbg2's frame-rate functions by their shape), and stops at the first thing it can't handle with
# a message naming the disc, its version and its hashes. Please report that message (an issue on GitHub).
#
# The lifted code (build-game\gen-tbg1, gen-tbg2) and the executables are derived from your disc: they stay on this
# PC.
#
# Keep this file ASCII-only and Windows PowerShell 5.1-compatible.
param(
    [string]$Disc = "",
    [switch]$Run,
    [switch]$Pull,     # get the latest code first (Update Tokyo Bus Guide.bat)
    [switch]$Play,     # start the game if it's built (Play Tokyo Bus Guide.bat); else build it, then start it
    [switch]$ChooseDisc,
    [ValidateSet("auto", "clang", "msvc")][string]$Compiler = "auto",   # the game's compiler: auto takes Clang if it is installed
    [switch]$Unchecked   # build another version of either disc, unchecked (qilin lift --unchecked)
)
$ErrorActionPreference = "Stop"
trap {   # any failure: say what in one red line, and end with an error code
    Write-Host ""
    Write-Host "Stopped: $_" -ForegroundColor Red
    exit 1
}
$root = Split-Path -Parent $PSScriptRoot
$build = Join-Path $root "build-game"
$lastFile = Join-Path $build "last-game.txt"
# The two games: the key (the executable is tokyobus_<key>), the disc's product number as identify reports it, the title.
$games = @(
    @{ Key = "tbg1"; Id = "SLPM-65032"; Title = "Tokyo Bus Guide" },
    @{ Key = "tbg2"; Id = "SLPM-65982"; Title = "Tokyo Bus Guide 2" }
)
function Get-DiscFile([string]$key) { return Join-Path $build "disc-$key.txt" }
# A remembered name or path (build-game\*.txt): "" for an empty or cut-short file, which would otherwise stop the
# script with "You cannot call a method on a null-valued expression" at every start until the file was deleted.
function Read-Remembered([string]$file) {
    $text = Get-Content -LiteralPath $file -Raw
    if ($null -eq $text) { return "" }
    return $text.Trim()
}
$onWindows = ($PSVersionTable.PSEdition -eq "Desktop") -or $IsWindows   # Windows PowerShell 5.1 has no $IsWindows

$exe = if ($onWindows) { ".exe" } else { "" }
function Find-Built([string]$name) {
    # (Visual Studio's build puts it in Release, Ninja's in the folder itself.)
    return @((Join-Path $build "Release/$name$exe"), (Join-Path $build "$name$exe")) | Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
}

if ($Play -and -not $Disc -and -not $ChooseDisc -and (Test-Path -LiteralPath $lastFile)) {
    $key = Read-Remembered $lastFile
    $built = Find-Built "tokyobus_$key"
    $discFile = Get-DiscFile $key
    if ($built -and (Test-Path -LiteralPath $discFile)) {
        $last = Read-Remembered $discFile
        if ($last -and (Test-Path -LiteralPath $last)) {
            # (-WorkingDirectory reads wildcards: a project folder named with [ ] is escaped.)
            Start-Process -FilePath $built -ArgumentList "`"$last`"" -WorkingDirectory ([WildcardPattern]::Escape((Split-Path -Parent $built)))
            exit 0
        }
    }
}
if ($Play) {
    Write-Host "The game isn't built yet (or its disc moved): building it now. The first build takes a long while."
    $Run = $true
}

function Invoke-Step([string]$what, [string]$exe, [string[]]$arguments) {
    Write-Host "== $what" -ForegroundColor Cyan
    & $exe @arguments
    if ($LASTEXITCODE -ne 0) { throw "$what failed (exit code $LASTEXITCODE)" }
}

# CMake: on the PATH, else the one Visual Studio installs, else the usual place.
function Add-Tool([string]$name, [string[]]$folders) {
    if (Get-Command $name -ErrorAction SilentlyContinue) { return $true }
    foreach ($f in $folders) {
        if ($f -and (Test-Path -LiteralPath (Join-Path $f "$name.exe"))) {
            $env:PATH = "$f;$env:PATH"
            return $true
        }
    }
    return $false
}
if ($onWindows) {
    $vs = ""
    $vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
    if (Test-Path -LiteralPath $vswhere) { $vs = & $vswhere -latest -products * -property installationPath | Select-Object -First 1 }
    $ide = if ($vs) { Join-Path $vs "Common7\IDE\CommonExtensions\Microsoft" } else { "" }
    $haveCmake = Add-Tool "cmake" @($(if ($ide) { Join-Path $ide "CMake\CMake\bin" }), (Join-Path $env:ProgramFiles "CMake\bin"))
    # Git for -Pull (Update Tokyo Bus Guide.bat): Git for Windows, or the one Visual Studio brings, as analyse-game.ps1 finds it.
    $haveGit = Add-Tool "git" @((Join-Path $env:ProgramFiles "Git\cmd"), $(if ($ide) { Join-Path $ide "TeamFoundation\Team Explorer\Git\cmd" }))
    if (-not $vs) { throw "Visual Studio 2022 wasn't found. Install it (the free Community edition) with 'Desktop development with C++'." }
    if (-not $haveCmake) { throw "CMake wasn't found. In the Visual Studio Installer, add 'C++ CMake tools for Windows'." }
    if ($Pull -and -not $haveGit) { throw "Git wasn't found. Install Git for Windows (git-scm.com), or add 'Git for Windows' in the Visual Studio Installer." }
} elseif (-not (Get-Command cmake -ErrorAction SilentlyContinue)) {
    throw "CMake isn't installed."
}

# The compiler. A configured build folder keeps the one it was made with; a new one takes Clang (clang-cl, 19 or
# newer) if it is installed, from Visual Studio or LLVM's installer, else Visual Studio's own.
function Find-ClangCl {
    $candidates = @()
    if ($vs) { $candidates += Join-Path $vs "VC\Tools\Llvm\x64\bin\clang-cl.exe" }
    if ($env:ProgramFiles) { $candidates += Join-Path $env:ProgramFiles "LLVM\bin\clang-cl.exe" }
    $onPath = Get-Command clang-cl -ErrorAction SilentlyContinue
    if ($onPath) { $candidates += $onPath.Source }
    foreach ($c in $candidates) {
        if (-not (Test-Path -LiteralPath $c)) { continue }
        $ErrorActionPreference = "Continue"   # (a line on stderr would stop Windows PowerShell 5.1 here: see identify below)
        $version = (& $c --version 2>$null | Select-Object -First 1)
        $ErrorActionPreference = "Stop"
        if ($version -match "clang version (\d+)\." -and [int]$Matches[1] -ge 19) { return $c }
    }
    return ""
}
$cache = Join-Path $build "CMakeCache.txt"
$madeWith = ""   # the compiler an existing build folder was set up for
$madeClang = ""
if (Test-Path -LiteralPath $cache) {
    $generator = Select-String -LiteralPath $cache -Pattern "^CMAKE_GENERATOR:\w+=(.*)$" | Select-Object -First 1
    $made = Select-String -LiteralPath $cache -Pattern "^CMAKE_CXX_COMPILER:\w+=(.*)$" | Select-Object -First 1
    if ($generator -and $generator.Matches[0].Groups[1].Value -match "^Visual Studio") {
        $madeWith = "msvc"   # (this script sets up Visual Studio's builds with its own compiler)
    } elseif ($made -and $made.Matches[0].Groups[1].Value -match "clang") {
        $madeWith = "clang"
        $madeClang = $made.Matches[0].Groups[1].Value
    } elseif ($made) {
        $madeWith = "msvc"
    }
}
$clangCl = ""
if ($onWindows) {
    if ($madeWith -and $Compiler -ne "auto" -and $Compiler -ne $madeWith) {
        throw "build-game was set up for $madeWith. To build with $Compiler, delete the folder build-game (everything in it is made again)."
    }
    $use = if ($madeWith) { $madeWith } elseif ($Compiler -ne "auto") { $Compiler } else { "" }
    if ($madeWith -eq "clang") {
        if (-not (Test-Path -LiteralPath $madeClang)) { throw "build-game was set up with $madeClang, which isn't there any more: delete the folder build-game and build again." }
        $clangCl = $madeClang
    } elseif ($use -ne "msvc") {
        $clangCl = Find-ClangCl
        if (-not $clangCl -and $use -eq "clang") {
            throw "Clang 19 or newer wasn't found. In the Visual Studio Installer, add 'C++ Clang Compiler for Windows' (or install LLVM)."
        }
    }
    if ($clangCl) {
        # Ninja and the developer environment (the Windows SDK's headers and libraries) for clang-cl.
        if (-not (Add-Tool "ninja" @($(if ($ide) { Join-Path $ide "CMake\Ninja" })))) {
            throw "Ninja wasn't found (Visual Studio's 'C++ CMake tools for Windows' brings it)."
        }
        $vcvars = Join-Path $vs "VC\Auxiliary\Build\vcvars64.bat"
        if (-not (Test-Path -LiteralPath $vcvars)) { throw "Visual Studio's vcvars64.bat isn't there ($vcvars)." }
        foreach ($line in (& cmd.exe /c "`"$vcvars`" >nul && set")) {
            if ($line -match "^([^=]+)=(.*)$") { [Environment]::SetEnvironmentVariable($Matches[1], $Matches[2]) }
        }
        Write-Host "Compiler: Clang ($clangCl)"
    } else {
        Write-Host "Compiler: Visual Studio's"
    }
}

if ($Pull) {
    Write-Host "== Getting the latest code" -ForegroundColor Cyan
    # (A project downloaded as a ZIP has no Git history to update from: git's own "not a git repository" says less.)
    if (-not (Test-Path -LiteralPath (Join-Path $root ".git"))) {
        throw "this project folder wasn't made with 'git clone', so it can't be updated in place. Download the latest code again (or clone it with Git), then use Play Tokyo Bus Guide.bat."
    }
    & git -C $root pull --ff-only
    if ($LASTEXITCODE -ne 0) { throw "git pull failed (exit code $LASTEXITCODE). If you changed files in the project folder, that's why." }
}

# Your disc: the one given, else the one played last, else ask.
if (-not $Disc -and -not $ChooseDisc -and (Test-Path -LiteralPath $lastFile)) {
    $lastKey = Read-Remembered $lastFile
    $discFile = Get-DiscFile $lastKey
    if ($lastKey -and (Test-Path -LiteralPath $discFile)) { $Disc = Read-Remembered $discFile }
}
if (-not $Disc -or -not (Test-Path -LiteralPath $Disc)) {
    if ($Disc) { Write-Host "$Disc isn't there any more: choose your disc again." -ForegroundColor Yellow }
    if (-not $onWindows) { throw "give your disc image with -Disc <path.iso>" }
    Add-Type -AssemblyName System.Windows.Forms
    $dialog = New-Object System.Windows.Forms.OpenFileDialog
    $dialog.Title = "Choose your disc image of Tokyo Bus Guide or Tokyo Bus Guide 2 (.iso, .bin or .cue)"
    $dialog.Filter = "PlayStation 2 disc images (*.iso;*.bin;*.cue)|*.iso;*.bin;*.cue|All files (*.*)|*.*"
    if ($dialog.ShowDialog() -ne [System.Windows.Forms.DialogResult]::OK) { throw "no disc chosen" }
    $Disc = $dialog.FileName
}
$Disc = (Resolve-Path -LiteralPath $Disc).Path

# The tools first: the lifted code doesn't exist yet, so the game isn't part of this configuration.
$configure = @("-S", $root, "-B", $build)
if ($onWindows -and -not (Test-Path -LiteralPath $cache)) {
    if ($clangCl) {
        $configure += @("-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_C_COMPILER=$clangCl", "-DCMAKE_CXX_COMPILER=$clangCl")
        $lld = Join-Path (Split-Path -Parent $clangCl) "lld-link.exe"
        if (Test-Path -LiteralPath $lld) { $configure += "-DCMAKE_LINKER=$lld" }
    } else {
        $configure += @("-G", "Visual Studio 17 2022", "-A", "x64")
    }
}
if (-not $onWindows) { $configure += "-DCMAKE_BUILD_TYPE=Release" }
Invoke-Step "Configuring" "cmake" $configure
Invoke-Step "Building the qilin tool" "cmake" @("--build", $build, "--config", "Release", "--target", "qilin", "--parallel")
$qilin = Find-Built "qilin"
if (-not $qilin) { throw "built, but qilin$exe isn't where it should be" }

# Which game the disc is, as the players' launcher checks it (qilin identify's JSON: the disc's product number).
Write-Host "== Checking your disc" -ForegroundColor Cyan
# (Its reasons for a developer go to stderr: under "Stop", Windows PowerShell 5.1 would stop at the first such line, even
# discarded, before the player's message in the JSON is shown.)
$ErrorActionPreference = "Continue"
$answer = (& $qilin identify $Disc --json 2>$null | Out-String)
$ErrorActionPreference = "Stop"
$identified = $null
try { $identified = $answer | ConvertFrom-Json } catch { throw "qilin identify gave no answer for $Disc ($answer)" }
if (-not $identified) { throw "qilin identify gave no answer for $Disc" }
$game = $games | Where-Object { $_.Id -eq $identified.id } | Select-Object -First 1
if (-not $game) {
    $why = if ($identified.message) { $identified.message } else { "it isn't SLPM-65032 or SLPM-65982" }
    throw "this disc isn't one this project builds: $why"
}
# The right game but an unusable copy (an incomplete dump, a different version): identify says why. With -Unchecked, a
# different version of the right game (whole: nothing missing, not trimmed) goes on, unchecked.
$uncheckedBuild = $false
if ($identified.ok -ne $true) {
    $why = if ($identified.message) { $identified.message } else { "qilin identify refused it" }
    $otherVersion = $identified.game -and ($identified.truncated -ne $true) -and (@($identified.missing).Count -eq 0)
    if (-not ($Unchecked -and $otherVersion)) {
        if ($otherVersion) { $why += " To try the recompiler on it anyway, build with -Unchecked (the game itself stops at start: it is made from the supported program)." }
        throw $why
    }
    $uncheckedBuild = $true
    Write-Host "$why Going on with an experimental build (-Unchecked): if a step stops, please report its message." -ForegroundColor Yellow
} else {
    Write-Host $identified.message
}
$key = $game.Key
$gen = Join-Path $build "gen-$key"
Set-Content -LiteralPath (Get-DiscFile $key) -Value $Disc -Encoding UTF8
Set-Content -LiteralPath $lastFile -Value $key -Encoding UTF8

# Your disc's program, to C++: the EE's code, then the VU microprograms it uploads.
$uncheckedArgs = if ($uncheckedBuild) { @("--unchecked") } else { @() }
Invoke-Step "Recompiling $($game.Title)'s program (the EE)" $qilin (@("lift", $Disc, "--out", $gen) + $uncheckedArgs)
Invoke-Step "Translating its VU microprograms" $qilin (@("vu", $Disc, "--out", $gen) + $uncheckedArgs)

# How many of the game's files to compile at once: one per core, but no more
# than the memory free now holds, 2 GB kept back. Measured on these games'
# largest lifted files (/O2): Visual Studio's compiler peaked at 1.8 GB on
# tbg1's largest VU program and 0.2-0.4 GB on the largest EE files, so 3 GB
# are counted for each; Clang at 0.3 GB, so 1 GB. (The PS3 sister project's 8
# and 3 GB, taken before, held a 16 GB PC to one file at a time.) Visual
# Studio's count is given through _CL_ (which comes after the project's own
# /MP) at build time, so a different count never rebuilds anything; Ninja's is
# its own.
$jobs = 1
$perJobGB = if ($clangCl) { 1 } else { 3 }
if ($onWindows) {
    $cores = [Environment]::ProcessorCount
    $os = Get-CimInstance Win32_OperatingSystem
    $memoryGB = [int][math]::Floor($os.TotalVisibleMemorySize / 1MB)
    $freeGB = [int][math]::Floor($os.FreePhysicalMemory / 1MB)
    $jobs = [int][math]::Max(1, [math]::Min([int]$cores, [int][math]::Floor(($freeGB - 2) / $perJobGB)))
    Write-Host "Compiling $jobs file(s) at once ($cores cores; $freeGB of $memoryGB GB of memory free)"
    if (-not $clangCl) { $env:_CL_ = "/MP$jobs" }
}

# The game, from that.
Invoke-Step "Configuring the game" "cmake" @("-S", $root, "-B", $build, "-DQILIN_GEN_DIR_$($key.ToUpper())=$gen")
$parallel = if ($clangCl) { "$jobs" } else { "1" }
Invoke-Step "Building $($game.Title) (the first time takes a long while)" "cmake" @("--build", $build, "--config", "Release", "--target", "tokyobus_$key", "--parallel", $parallel)
$program = Find-Built "tokyobus_$key"
if (-not $program) { throw "built, but tokyobus_$key$exe isn't where it should be" }

Write-Host ""
Write-Host "Built: $program" -ForegroundColor Green
Write-Host "It is made from your disc: keep it on this PC."
if ($Run) {
    Write-Host "== Starting the game" -ForegroundColor Cyan
    & $program $Disc
    # (Exit code 3, not the game's own: the .bat files tell a game that stopped on an error from a build that did.)
    if ($LASTEXITCODE -ne 0) {
        Write-Host ""
        Write-Host "The game stopped with an error (exit code $LASTEXITCODE). Its message is above, and in tokyobus.log in the game's data folder." -ForegroundColor Yellow
        exit 3
    }
    exit 0
}
