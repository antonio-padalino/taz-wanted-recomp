@echo off
rem Starts the latest verified-playable build (play\taz.exe, see play\BUILDS.txt).
rem The runtime log goes to play\last_run.log; if the game crashes, its end is shown here.
title Taz: Wanted (recompiled)
cd /d "%~dp0"

if not exist "play\taz.exe" (
    echo No playable build published yet: run tools\publish_build.py after building.
    pause
    exit /b 1
)

for /f "usebackq delims=" %%L in ("play\BUILDS.txt") do (
    echo Build: %%L
    goto :run
)
:run
echo Starting... (log: play\last_run.log)
"play\taz.exe" "game\disc_files\TAZ.EXE" %* 2> "play\last_run.log"
set CODE=%ERRORLEVEL%

if %CODE% NEQ 0 (
    echo.
    echo The game stopped with code %CODE%. Last lines of play\last_run.log:
    echo ------------------------------------------------------------------
    powershell -NoProfile -Command "Get-Content -Tail 12 'play\last_run.log'"
    echo ------------------------------------------------------------------
    echo To report it, open an issue on the project page with this output ^(or the whole log^).
    pause
)
