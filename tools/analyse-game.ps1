# Builds the qilin tool and runs the first analysis on your disc of Tokyo Bus Guide or Tokyo Bus Guide 2.
#
#   powershell -ExecutionPolicy Bypass -File tools\analyse-game.ps1 [-Disc <path.iso>] [-ChooseDisc] [-Pull]
#
# On Windows, "Analyse game.bat" in the project's folder runs it for you: double-click it. It needs Visual Studio
# 2022 17.10 or newer (with "Desktop development with C++") and finds its CMake and Git itself, from any window.
# -Disc is your disc image (.iso). With no -Disc it uses the one it used last (build\disc-path.txt), else asks with a
# file picker. Everything it writes goes to analysis-out\<the disc's file name>\ (never committed): the game and its
# ELF (qilin info), the disc's files, the IOP modules, the EE code's instruction profile and control flow, and the VU
# microprograms found.
#
# Keep this file ASCII-only and Windows PowerShell 5.1-compatible.
param(
    [string]$Disc = "",
    [switch]$ChooseDisc,
    [switch]$Pull
)
$ErrorActionPreference = "Stop"
trap {   # any failure: say what in one red line, and end with an error code
    Write-Host ""
    Write-Host "Stopped: $_" -ForegroundColor Red
    exit 1
}
$root = Split-Path -Parent $PSScriptRoot
$build = Join-Path $root "build"
$out = Join-Path $root "analysis-out"
$discFile = Join-Path $build "disc-path.txt"
$onWindows = ($PSVersionTable.PSEdition -eq "Desktop") -or $IsWindows   # Windows PowerShell 5.1 has no $IsWindows

function Invoke-Step([string]$what, [string]$exe, [string[]]$arguments) {
    Write-Host "== $what" -ForegroundColor Cyan
    & $exe @arguments
    if ($LASTEXITCODE -ne 0) { throw "$what failed (exit code $LASTEXITCODE)" }
}

# qilin's output to a file and to the screen. Its messages (stderr) stay on the screen.
function Save-Output([string]$what, [string]$exe, [string[]]$arguments, [string]$file, [switch]$Show) {
    Write-Host "== $what" -ForegroundColor Cyan
    $lines = & $exe @arguments
    $code = $LASTEXITCODE
    if ($lines) { Set-Content -LiteralPath $file -Value $lines -Encoding UTF8 }
    if ($Show -and $lines) { $lines | ForEach-Object { Write-Host $_ } }
    if ($code -ne 0) { throw "$what stopped (exit code $code): the message above says why" }
}

# CMake and Git: on the PATH, else the ones Visual Studio installs, else the usual places.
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
    $haveGit = Add-Tool "git" @((Join-Path $env:ProgramFiles "Git\cmd"), $(if ($ide) { Join-Path $ide "TeamFoundation\Team Explorer\Git\cmd" }))
    if (-not $vs) { throw "Visual Studio 2022 wasn't found. Install it (the free Community edition) with 'Desktop development with C++'." }
    if (-not $haveCmake) { throw "CMake wasn't found. In the Visual Studio Installer, add 'C++ CMake tools for Windows'." }
    if ($Pull -and -not $haveGit) { throw "Git wasn't found. Install Git for Windows (git-scm.com), or add 'Git for Windows' in the Visual Studio Installer." }
} elseif (-not (Get-Command cmake -ErrorAction SilentlyContinue)) {
    throw "CMake isn't installed."
}

if ($Pull) {
    Write-Host "== Getting the latest code" -ForegroundColor Cyan
    # (A project downloaded as a ZIP has no Git history to update from: git's own "not a git repository" says less.)
    if (-not (Test-Path -LiteralPath (Join-Path $root ".git"))) {
        throw "this project folder wasn't made with 'git clone', so it can't be updated in place: download the latest code again (or clone it with Git)."
    }
    & git -C $root pull --ff-only
    if ($LASTEXITCODE -ne 0) { throw "git pull failed (exit code $LASTEXITCODE). If you changed files in the project folder, that's why." }
}

# Your disc: the one used last, else ask.
# (An empty or cut-short build\disc-path.txt reads as no disc: the picker asks, rather than the script stopping.)
if (-not $Disc -and -not $ChooseDisc -and (Test-Path -LiteralPath $discFile)) {
    $remembered = Get-Content -LiteralPath $discFile -Raw
    if ($null -ne $remembered) { $Disc = $remembered.Trim() }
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
$out = Join-Path $out ([System.IO.Path]::GetFileNameWithoutExtension($Disc))

$configure = @("-S", $root, "-B", $build)
if ($onWindows -and -not (Test-Path -LiteralPath (Join-Path $build "CMakeCache.txt"))) { $configure += @("-G", "Visual Studio 17 2022", "-A", "x64") }
if (-not $onWindows) { $configure += "-DCMAKE_BUILD_TYPE=Release" }
Invoke-Step "Configuring" "cmake" $configure
Set-Content -LiteralPath $discFile -Value $Disc -Encoding UTF8
Invoke-Step "Building the qilin tool" "cmake" @("--build", $build, "--config", "Release", "--target", "qilin", "--parallel")
$exe = if ($onWindows) { ".exe" } else { "" }
$qilin = @((Join-Path $build "Release/qilin$exe"), (Join-Path $build "qilin$exe")) | Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
if (-not $qilin) { throw "built, but qilin$exe isn't where it should be" }

New-Item -ItemType Directory -Force -Path $out | Out-Null
Save-Output "The game and its program" $qilin @("info", $Disc) (Join-Path $out "info.txt") -Show
Save-Output "The disc's files" $qilin @("files", $Disc) (Join-Path $out "files.txt")
Save-Output "The IOP modules" $qilin @("irx", $Disc) (Join-Path $out "irx.txt") -Show
Save-Output "The EE code's instructions" $qilin @("insns", $Disc) (Join-Path $out "insns.txt")
Save-Output "Its control flow" $qilin @("cfg", $Disc, "--functions") (Join-Path $out "cfg.txt")
Save-Output "Its VU microprograms" $qilin @("vu", $Disc) (Join-Path $out "vu.txt") -Show

Write-Host ""
Write-Host "Done. The results are in $out" -ForegroundColor Green
Write-Host "They are derived from your disc: keep them on this PC (the folder is never committed)."
