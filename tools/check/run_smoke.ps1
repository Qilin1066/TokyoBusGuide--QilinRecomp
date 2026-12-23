# A scripted run of a game to a known screen (18 Wheeler's tools/check/run_smoke.ps1, for Tokyo Bus Guide): the inputs
# by the game's pictures (TOKYOBUS_PRESS's events, docs/machine.md), the game's own frames saved at given pictures
# (TOKYOBUS_SHOT_AT: the renderer's picture, never the window or the desktop), the run ended at the last of them
# (TOKYOBUS_PICTURES), in a data folder of its own. Exits non-zero, saying why, if the game fails, hangs or misses a
# picture.
#
#   powershell -File tools/check/run_smoke.ps1 -Runtime build/Release/tokyobus_tbg1.exe -Disc <tbg1.iso> `
#       -OutputDirectory smoke-title -Mode Title
#
# Modes (tbg1 1.04):
#   Title     the logos and the title screen.
#   Practice  Start and Circle through the card's slot select, a new file, the mode select and the practice menu, to
#             the bus on its practice course, Circle through the instructor's talk, Cross to shut the doors, then
#             the accelerator (R2's pressure): the bus drives off its first stop.
#   Wheel     as Practice, driven by a scripted steering wheel (steer, accel: pad_wheel's DualShock mapping).
#   Save      as Practice, then driven until the course ends and the game writes the memory card (a new file each
#             run): checked that the card has it, and, with -DataFolder kept from an earlier run, that the card was
#             copied into save-backups/card0 before it changed (docs/settings.md, "The saves' history").
# Modes (tbg2, SLPM-65982 1.02):
#   Tbg2Title  SUCCESS, VOLTEX and the title screen.
#   Tbg2Drive  Start, then Circle through the game select (a new game), the mascot's words, the mode select, Driver
#              Mode's departure, the course and the bus select, to the first stop (the passengers boarding) and on to
#              the doors closed and the bus at the stop's kerb, out on the street, then R1 (tbg2's accelerator) held
#              from picture 3700: the bus drives off the stop. Timed by VIF1 chains (TOKYOBUS_CLOCK=chains), so the
#              presses land on the same screens however fast the host runs; with -Environment TOKYOBUS_SPEED=2 about
#              a minute.
#   Tbg2Card   Start, Circle to the mode select, Options, Save, slot 1, Yes: the game writes its save to the card
#              (checked: memcards/card0/BISLPM-65982), as Save does for tbg1 but without a course. Timed by the game's
#              VIF1 chains (TOKYOBUS_CLOCK=chains), from a new data folder; with -Environment TOKYOBUS_SPEED=2 about 40 s.
# With a window (the GPU renderer: about 60 pictures a second) unless -Headless (the software renderer: slow, a few a
# second); -Headless -Gpu: the GPU renderer with no window (TOKYOBUS_HEADLESS=gpu), nothing shown on the desktop.
# Silent unless -Audible: the sound goes to SDL's dummy output (SDL_AUDIO_DRIVER=dummy), which still pulls the
# mixer at the sound card's rate, so -CaptureAudio's WAV is the same (and headless: the null card's). -Environment 'NAME=value;NAME=value' passes
# development switches to the game (TOKYOBUS_FPS=5, TOKYOBUS_PROFILE=..., TOKYOBUS_VU_RECORD=...: docs/machine.md)
# after the calling shell's TOKYOBUS_ ones are removed. ASCII and Windows PowerShell 5.1.
[CmdletBinding()]
param(
    [Parameter(Mandatory)] [string] $Runtime,
    [Parameter(Mandatory)] [string] $Disc,
    [Parameter(Mandatory)] [string] $OutputDirectory,
    [ValidateSet('Title', 'Practice', 'Wheel', 'Save', 'Tbg2Title', 'Tbg2Drive', 'Tbg2Card')] [string] $Mode = 'Title',
    [ValidateRange(1, 7200)] [int] $TimeoutSeconds = 1500,
    [string] $DataFolder = '',
    [switch] $Headless,
    [switch] $Gpu,
    [switch] $CaptureAudio,
    [switch] $Audible,
    [string[]] $Environment = @()
)

$ErrorActionPreference = 'Stop'
$runtimePath = (Resolve-Path -LiteralPath $Runtime).ProviderPath
$discPath = (Resolve-Path -LiteralPath $Disc).ProviderPath
$outputPath = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputDirectory)
if (Test-Path -LiteralPath $outputPath) { throw "The output directory already exists: $outputPath" }

# The title's Start (tapped ten pictures in every 40), then Circle through the card's slot select (slot 1), FILE SELECT
# (a new file), MODE SELECT and the instructor's words to the practice course (pictures by tbg1 1.04 in the window).
$menus = 'start@1500-1700/40,circle@1800-3100/40'
switch ($Mode) {
    Title {
        # SUCCESS, FORTYFIVE, the title screen.
        $presses = ''
        $frames = @(150, 450, 1200)
    }
    Practice {
        # The slot select, FILE SELECT, MODE SELECT, the menu, the bus at its first stop, the talk, the doors shut,
        # then R2 at about half pressure (tbg1's accelerator in its default layout; Circle is never a pedal): the bus
        # leaves the stop (straight on it meets the kerb within seconds, which ends the course).
        $presses = "$menus,circle@3900-5100/40,cross@5150,r2=120@5300+300"
        $frames = @(1800, 1900, 2000, 2100, 3300, 3800, 5450)
    }
    Wheel {
        # As Practice, with a scripted wheel connected from the start (pad_wheel's mapping: the pedals on R2 and L2,
        # the steering on the left stick).
        $presses = "$menus,circle@3900-5100/40,cross@5150,accel=50@5300+500,steer=-40@5400+200"
        $frames = @(2100, 3300, 5450)
    }
    Save {
        # The menus, then the practice course driven (Circle tapped, Triangle and Start now and then) until the game
        # writes the memory card (it saves after a course): with -DataFolder kept between runs, save-backups/ fills.
        $presses = "$menus,circle@3200-90000/40+30,triangle@3200-90000/2220,start@3200-90000/9000"
        $frames = @(3300, 6000, 9600)
    }
    Tbg2Title {
        # SUCCESS, VOLTEX, the title screen (pictures by tbg2 1.02 in the window).
        $presses = ''
        $frames = @(300, 1000, 1500)
    }
    Tbg2Drive {
        # The title's Start, Circle through the menus (the bus select about picture 2480), "Now Loading" (about 2900),
        # the first stop's boarding (about 3060), the doors closed and the view out on the street behind the bus
        # (about 3300). R1 (the accelerator in tbg2's Analog key configuration) at about half pressure from picture
        # 3700: the bus leaves the stop (about 27 km/h by 4200). By the host's clock the same presses landed on other
        # screens whenever the host fell behind (tbg2 never flips DISPFB), so this mode counts VIF1 chains.
        $presses = 'start@1300-1500/40,circle@1600-3300/60,r1=120@3700+600'
        $frames = @(1600, 2480, 3100, 3400, 3800, 4200)
    }
    Tbg2Card {
        # Start (tapped until the game select), Circle to the mode select, Down three times to Options, Circle, Down
        # four times to Save, Circle, Circle on slot 1, Left to Yes, Circle: "the save is done" (pictures by VIF1 chains).
        $presses = 'start@1300-1900/120,circle@2000-2120/60,down@2220,down@2260,down@2300,circle@2360,down@2500,down@2540,down@2580,down@2620,circle@2700,circle@2900,left@3000,circle@3060'
        $frames = @(2450, 3040, 3300)
    }
}

$endPicture = $frames[-1]
$profilePath = if ($DataFolder) { $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($DataFolder) } else { Join-Path $outputPath 'profile' }
$framesPath = Join-Path $outputPath 'frames'
$info = New-Object System.Diagnostics.ProcessStartInfo
$info.FileName = $runtimePath
$info.Arguments = '"' + $discPath + '"'
$info.UseShellExecute = $false
$info.CreateNoWindow = $true
$info.RedirectStandardOutput = $true
$info.RedirectStandardError = $true
$info.WorkingDirectory = $outputPath

# Every TOKYOBUS_ switch the calling shell has set (traces, clocks, shots) would change the run: only the ones set
# below reach the game. (QILIN_SAVE_DIR, the launcher's, too: the run has its own data folder.)
foreach ($name in @($info.EnvironmentVariables.Keys)) {
    if ($name -like 'TOKYOBUS_*' -or $name -eq 'QILIN_SAVE_DIR') { $info.EnvironmentVariables.Remove($name) }
}
if ($Gpu -and -not $Headless) { throw '-Gpu goes with -Headless (the window is the GPU renderer already).' }
if ($Headless) { $info.EnvironmentVariables['TOKYOBUS_HEADLESS'] = $(if ($Gpu) { 'gpu' } else { '1' }) }
if (-not $Audible) { $info.EnvironmentVariables['SDL_AUDIO_DRIVER'] = 'dummy' }
foreach ($pair in @($Environment | ForEach-Object { $_ -split ';' } | Where-Object { $_ })) {
    $eq = $pair.IndexOf('=')
    if ($eq -lt 1) { throw "-Environment wants NAME=value: $pair" }
    $info.EnvironmentVariables[$pair.Substring(0, $eq)] = $pair.Substring($eq + 1)
}
$info.EnvironmentVariables['TOKYOBUS_SAVE_DIR'] = $profilePath
if ($Mode -eq 'Tbg2Card' -or $Mode -eq 'Tbg2Drive') { $info.EnvironmentVariables['TOKYOBUS_CLOCK'] = 'chains' }
$info.EnvironmentVariables['TOKYOBUS_SHOTS'] = Join-Path $framesPath 'frame'
$info.EnvironmentVariables['TOKYOBUS_SHOT_AT'] = $frames -join ','
$info.EnvironmentVariables['TOKYOBUS_PICTURES'] = [string]$endPicture
if ($presses) { $info.EnvironmentVariables['TOKYOBUS_PRESS'] = $presses }
$wavPath = Join-Path $outputPath 'mix.wav'
if ($CaptureAudio) {
    $info.EnvironmentVariables['TOKYOBUS_WAV'] = $wavPath
}

$cardPath = Join-Path $profilePath 'memcards\card0'
$historyPath = Join-Path $profilePath 'save-backups\card0'
$hadSave = (Test-Path -LiteralPath $cardPath) -and @(Get-ChildItem -LiteralPath $cardPath).Count -gt 0
$copiesBefore = if (Test-Path -LiteralPath $historyPath) { @(Get-ChildItem -LiteralPath $historyPath -Directory).Count } else { 0 }
[void][IO.Directory]::CreateDirectory($outputPath)
[void][IO.Directory]::CreateDirectory($framesPath)
[void][IO.Directory]::CreateDirectory($profilePath)
$errorLog = Join-Path $outputPath 'stderr.log'
$stdout = [IO.File]::Open((Join-Path $outputPath 'stdout.log'), 'CreateNew', 'Write', 'Read')
try {
    $stderr = [IO.File]::Open($errorLog, 'CreateNew', 'Write', 'Read')
    try {
        $game = [Diagnostics.Process]::Start($info)
        try {
            $stdoutCopy = $game.StandardOutput.BaseStream.CopyToAsync($stdout)
            $stderrCopy = $game.StandardError.BaseStream.CopyToAsync($stderr)
            $finished = $game.WaitForExit(1000 * $TimeoutSeconds)
            if (-not $finished) {
                try { $game.Kill() }
                catch [InvalidOperationException] { if (-not $game.HasExited) { throw } }
                $game.WaitForExit()
            }
            [Threading.Tasks.Task]::WaitAll(@($stdoutCopy, $stderrCopy))
            if (-not $finished) { throw "The game exceeded $TimeoutSeconds seconds. See $errorLog." }
            if ($game.ExitCode -ne 0) { throw "The game exited with code $($game.ExitCode). See $errorLog." }
        } finally {
            $game.Dispose()
        }
    } finally {
        $stderr.Dispose()
    }
} finally {
    $stdout.Dispose()
}

if (-not (Select-String -LiteralPath $errorLog -Pattern "^TOKYOBUS_PICTURES: reached $endPicture$" -Quiet)) {
    throw "The game exited before reaching picture $endPicture. See $errorLog."
}
foreach ($frame in $frames) {
    $file = Join-Path $framesPath ('frame_{0:D5}.bmp' -f $frame)
    if (-not (Test-Path -LiteralPath $file -PathType Leaf)) { throw "Missing capture: $file" }
}
if ($Mode -eq 'Save') {
    $saves = if (Test-Path -LiteralPath $cardPath) { @(Get-ChildItem -LiteralPath $cardPath -Directory).Count } else { 0 }
    if ($saves -eq 0) { throw "The game wrote no save to $cardPath." }
    $copies = if (Test-Path -LiteralPath $historyPath) { @(Get-ChildItem -LiteralPath $historyPath -Directory).Count } else { 0 }
    if ($hadSave -and $copies -le $copiesBefore -and $copiesBefore -lt 5) { throw "The card wasn't copied into $historyPath before it changed." }
    Write-Output "Save: $saves save(s) on the card, $copies copies in the saves' history."
}
if ($Mode -eq 'Tbg2Card') {
    $save = Join-Path $cardPath 'BISLPM-65982\BISLPM-65982'
    if (-not (Test-Path -LiteralPath $save -PathType Leaf)) { throw "The game wrote no save to $save." }
    Write-Output "Tbg2Card: the save is on the card ($((Get-Item -LiteralPath $save).Length) bytes)."
}
if ($CaptureAudio) {
    $wav = [IO.File]::OpenRead($wavPath)
    try {
        $header = New-Object byte[] 44
        if ($wav.Read($header, 0, $header.Length) -ne $header.Length -or
            [Text.Encoding]::ASCII.GetString($header, 0, 4) -ne 'RIFF' -or
            [Text.Encoding]::ASCII.GetString($header, 8, 4) -ne 'WAVE' -or
            [Text.Encoding]::ASCII.GetString($header, 36, 4) -ne 'data' -or
            [BitConverter]::ToUInt16($header, 22) -ne 2 -or
            [BitConverter]::ToUInt32($header, 24) -ne 48000 -or
            [BitConverter]::ToUInt16($header, 34) -ne 16 -or
            [BitConverter]::ToUInt32($header, 4) -ne ($wav.Length - 8) -or
            [BitConverter]::ToUInt32($header, 40) -ne ($wav.Length - 44) -or $wav.Length -le 44) {
            throw "Invalid audio capture: $wavPath"
        }
    } finally {
        $wav.Dispose()
    }
}
Write-Output "$Mode reached picture $endPicture. Captures and logs are in $outputPath."
