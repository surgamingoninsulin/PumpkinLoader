@echo off
setlocal
rem Makes dist\PumpkinLoader-<version>.zip with only the loader (no mods) + PumpkinLoader.exe.
rem Run build.bat first.
cd /d "%~dp0"
set /p VER=<VERSION
set "OUT=dist\PumpkinLoader-%VER%"
set "W=%OUT%\PumpkinOnline\Binaries\Win64"

for %%F in (app\PumpkinLoader.exe PumpkinLoader.dll PumpkinLoader.Lua.dll) do (
    if not exist "build\%%F" (
        echo [FAIL] build\%%F missing - run build.bat first.
        exit /b 1
    )
)
if exist "%OUT%" rmdir /s /q "%OUT%"
if exist "%OUT%.zip" del "%OUT%.zip"
mkdir "%W%\PumpkinLoader\Mods" || goto :fail

copy /Y build\app\PumpkinLoader.exe "%OUT%\" >nul || goto :fail
copy /Y build\app\PumpkinLoader.exe "%W%\" >nul || goto :fail
copy /Y build\PumpkinLoader.dll "%W%\PumpkinLoader\" >nul || goto :fail
copy /Y build\PumpkinLoader.Lua.dll "%W%\PumpkinLoader\" >nul || goto :fail
copy /Y installer\dist\THIRD_PARTY_NOTICES.txt "%OUT%\" >nul || goto :fail
powershell -NoProfile -Command "(Get-Content -Raw 'installer\dist\README.txt').Replace('@VER@','%VER%') | Set-Content -NoNewline -Encoding UTF8 '%OUT%\README.txt'" || goto :fail
> "%W%\PumpkinLoader\Mods\Put your mods here.txt" echo Put each mod in its own folder here, for example Mods\MyMod\mod.json

powershell -NoProfile -Command "Compress-Archive -Path '%OUT%\*' -DestinationPath '%OUT%.zip' -Force" || goto :fail
echo [OK] %OUT%.zip
exit /b 0
:fail
echo [FAIL] Packaging failed.
exit /b 1
