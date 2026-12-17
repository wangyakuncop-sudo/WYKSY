@echo off
rem ============================================================================
rem  Build WI.Speech.Tsf (TSF text service DLL) for x64 and x86.
rem
rem    build.cmd          -> both architectures
rem    build.cmd x64      -> x64 only
rem    build.cmd x86      -> x86 only
rem
rem  IMPORTANT: keep this file ASCII-only (cmd.exe parses .cmd in the OEM
rem  code page, UTF-8 Chinese comments break the script).
rem ============================================================================
setlocal

set "VSROOT=C:\Program Files\Microsoft Visual Studio\18\Community"
if not exist "%VSROOT%\VC\Auxiliary\Build\vcvars64.bat" (
    echo [error] Visual Studio not found: %VSROOT%
    exit /b 1
)

set "CMAKE=%VSROOT%\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
cd /d "%~dp0"

set "TARGETS=%~1"
if "%TARGETS%"=="" set "TARGETS=x64 x86"

call :build_one x64
if errorlevel 1 exit /b 1

if /i "%TARGETS%"=="x64" exit /b 0

call :build_one x86
if errorlevel 1 exit /b 1

exit /b 0

:build_one
set "ARCH=%~1"
set "BDIR=build\%ARCH%"
if /i "%ARCH%"=="x64" (
    call "%VSROOT%\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
) else (
    call "%VSROOT%\VC\Auxiliary\Build\vcvars32.bat" >nul 2>&1
)
if errorlevel 1 (
    echo [error] vcvars failed for %ARCH%
    exit /b 1
)

if not exist "%BDIR%\CMakeCache.txt" (
    "%CMAKE%" -S . -B "%BDIR%" -G Ninja -DCMAKE_BUILD_TYPE=Release
    if errorlevel 1 exit /b 1
)

"%CMAKE%" --build "%BDIR%"
if errorlevel 1 exit /b 1

echo [ok] %BDIR%\WI.Speech.Tsf.dll
exit /b 0
