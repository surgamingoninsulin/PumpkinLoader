@echo off
setlocal
rem Builds PumpkinLoader (Release) with Visual Studio 2026's MSVC, CMake and Ninja.
set "VS=C:\Program Files\Microsoft Visual Studio\18\Community"
call "%VS%\VC\Auxiliary\Build\vcvars64.bat" >nul || goto :fail
set "PATH=%VS%\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin;%VS%\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja;%PATH%"
cd /d "%~dp0"
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release || goto :fail
cmake --build build || goto :fail
echo.
echo [OK] Built: build\xinput1_3.dll and build\PumpkinLoader.dll
exit /b 0
:fail
echo [FAIL] Build failed.
exit /b 1
