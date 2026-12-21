@echo off
rem Play Tokyo Bus Guide (or Tokyo Bus Guide 2): double-click. Starts the game
rem played last; the first time (or if it isn't built yet) it asks for your
rem disc image (.iso) and builds the game from it first, which takes a long
rem while. To set up the other game, run it with -ChooseDisc. (The project is
rem being brought up: Tokyo Bus Guide plays, Tokyo Bus Guide 2 drives its
rem courses; its saves aren't checked yet.
rem README.md has the state.)
setlocal
cd /d "%~dp0"
powershell -NoProfile -ExecutionPolicy Bypass -File "tools\build-tokyobus.ps1" -Play %*
if errorlevel 3 (
    pause
) else if errorlevel 1 (
    echo.
    echo The build stopped. The message above says where; copy it.
    pause
)
