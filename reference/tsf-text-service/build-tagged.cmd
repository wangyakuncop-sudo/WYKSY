@echo off
rem Build a tagged copy (the plain DLL is locked while loaded into app processes).
rem   build-tagged.cmd x64 -v2
setlocal
set "VSROOT=C:\Program Files\Microsoft Visual Studio\18\Community"
set "CMAKE=%VSROOT%\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
set "ARCH=%~1"
set "TAG=%~2"
if "%ARCH%"=="" set "ARCH=x64"
if "%TAG%"=="" set "TAG=-v2"
set "BDIR=build\%ARCH%%TAG%"

cd /d "%~dp0"
if /i "%ARCH%"=="x64" (
    call "%VSROOT%\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
) else (
    call "%VSROOT%\VC\Auxiliary\Build\vcvars32.bat" >nul 2>&1
)
if errorlevel 1 exit /b 1

"%CMAKE%" -S . -B "%BDIR%" -G Ninja -DCMAKE_BUILD_TYPE=Release "-DWI_TSF_TAG=%TAG%"
if errorlevel 1 exit /b 1
"%CMAKE%" --build "%BDIR%"
if errorlevel 1 exit /b 1
echo [ok] %BDIR%
exit /b 0
