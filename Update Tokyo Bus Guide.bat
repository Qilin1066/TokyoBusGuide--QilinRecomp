@echo off
rem Update Tokyo Bus Guide: double-click. Gets the latest code from GitHub,
rem rebuilds what changed from your disc, and starts the game played last.
setlocal
cd /d "%~dp0"
powershell -NoProfile -ExecutionPolicy Bypass -File "tools\build-tokyobus.ps1" -Pull -Run %*
if errorlevel 3 (
    pause
) else if errorlevel 1 (
    echo.
    echo The update stopped. The message above says where; copy it.
    pause
)
