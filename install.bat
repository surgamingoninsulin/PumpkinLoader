@echo off
setlocal
rem Installs PumpkinLoader into Pumpkin Days.
rem If UE4SS is present, it is MOVED (not deleted) to a dated backup folder first.
rem Usage: install.bat ["<game folder>"] [examples]   (default folder: I:\Apps\Steam\steamapps\common\Pumpkin Online)
rem        "examples" also copies the example mods (HelloMod, HelloLua, BothMod, TextureExample) into PumpkinLoader\Mods.

set "GAME=%~1"
if "%GAME%"=="" set "GAME=I:\Apps\Steam\steamapps\common\Pumpkin Online"
set "BIN=%GAME%\PumpkinOnline\Binaries\Win64"
set "SRC=%~dp0build"

if not exist "%BIN%\PumpkinOnline-Win64-Shipping.exe" (
    echo [FAIL] Game exe not found in "%BIN%"
    exit /b 1
)
powershell -NoProfile -Command "if (Get-Process PumpkinOnline-Win64-Shipping -ErrorAction SilentlyContinue) { exit 1 }" || (
    echo [FAIL] Close Pumpkin Days first.
    exit /b 1
)
if not exist "%SRC%\PumpkinLoader.dll" (
    echo [FAIL] Build first: run build.bat
    exit /b 1
)

rem --- move UE4SS out of the game (only if its settings file is there, so we never move our own proxy)
for /f %%D in ('powershell -NoProfile -Command "Get-Date -Format yyyy-MM-dd_HHmmss"') do set "STAMP=%%D"
set "UBK=%GAME%\Project Json Mods Folder\Backups\UE4SS_removed_%STAMP%"
if exist "%BIN%\UE4SS-settings.ini" call :moveue4ss
if errorlevel 1 exit /b 1

if not exist "%BIN%\PumpkinLoader" mkdir "%BIN%\PumpkinLoader"
copy /Y "%SRC%\xinput1_3.dll" "%BIN%\xinput1_3.dll" >nul || goto :copyfail
copy /Y "%SRC%\PumpkinLoader.dll" "%BIN%\PumpkinLoader\PumpkinLoader.dll" >nul || goto :copyfail
copy /Y "%SRC%\PumpkinLoader.Lua.dll" "%BIN%\PumpkinLoader\PumpkinLoader.Lua.dll" >nul || goto :copyfail
if /I "%~2"=="examples" robocopy "%SRC%\mods" "%BIN%\PumpkinLoader\Mods" /E /NFL /NDL /NJH /NJS /NP >nul
echo [OK] PumpkinLoader installed in "%BIN%"
echo      Log after launch: "%BIN%\PumpkinLoader\PumpkinLoader.log"
exit /b 0

:copyfail
echo [FAIL] Copy failed.
exit /b 1

:moveue4ss
mkdir "%UBK%" || exit /b 1
for %%F in (xinput1_3.dll UE4SS-settings.ini UE4SS.log imgui.ini) do (
    if exist "%BIN%\%%F" move /Y "%BIN%\%%F" "%UBK%\" >nul || exit /b 1
)
for %%D in (Mods UE4SS_Signatures MemberVarLayoutTemplates VTableLayoutTemplates) do (
    if exist "%BIN%\%%D" move /Y "%BIN%\%%D" "%UBK%\%%D" >nul || exit /b 1
)
echo [OK] UE4SS moved to "%UBK%"
exit /b 0
