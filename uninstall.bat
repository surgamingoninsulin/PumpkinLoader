@echo off
setlocal
rem Removes PumpkinLoader from Pumpkin Days. Your mods in PumpkinLoader\Mods are kept
rem (renamed to PumpkinLoader_removed_<date>) so nothing is lost.
rem Usage: uninstall.bat ["<game folder>"]

set "GAME=%~1"
if "%GAME%"=="" set "GAME=I:\Apps\Steam\steamapps\common\Pumpkin Online"
set "BIN=%GAME%\PumpkinOnline\Binaries\Win64"

powershell -NoProfile -Command "if (Get-Process PumpkinOnline-Win64-Shipping -ErrorAction SilentlyContinue) { exit 1 }" || (
    echo [FAIL] Close Pumpkin Days first.
    exit /b 1
)
if exist "%BIN%\UE4SS-settings.ini" (
    echo [STOP] xinput1_3.dll belongs to UE4SS, not PumpkinLoader. Nothing removed.
    exit /b 1
)
if exist "%BIN%\xinput1_3.dll" del "%BIN%\xinput1_3.dll"
if exist "%BIN%\PumpkinLoader" (
    for /f %%D in ('powershell -NoProfile -Command "Get-Date -Format yyyy-MM-dd_HHmmss"') do ren "%BIN%\PumpkinLoader" "PumpkinLoader_removed_%%D"
)
echo [OK] PumpkinLoader removed. The game now runs without any loader.
exit /b 0
