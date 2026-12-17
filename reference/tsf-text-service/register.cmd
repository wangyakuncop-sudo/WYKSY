@echo off
rem ============================================================================
rem  Register the TSF text service. MUST run as Administrator (writes HKLM).
rem  Keep ASCII-only.
rem ============================================================================
setlocal
cd /d "%~dp0"

net session >nul 2>&1
if errorlevel 1 (
    echo [error] run this script from an elevated command prompt / PowerShell.
    pause
    exit /b 1
)

set "DLL64=%~dp0build\x64\WI.Speech.Tsf.dll"
set "DLL32=%~dp0build\x86\WI.Speech.Tsf.dll"

if exist "%DLL64%" (
    echo [64] regsvr32 "%DLL64%"
    regsvr32 /s /n /i:"WI speech" "%DLL64%"
    if errorlevel 1 echo [warn] regsvr32 x64 returned %errorlevel%
) else (
    echo [warn] x64 DLL not built
)

if exist "%DLL32%" (
    echo [32] "%SystemRoot%\SysWOW64\regsvr32.exe" "%DLL32%"
    "%SystemRoot%\SysWOW64\regsvr32.exe" /s "%DLL32%"
    if errorlevel 1 echo [warn] regsvr32 x86 returned %errorlevel%
) else (
    echo [warn] x86 DLL not built
)

echo.
echo Done. Open Settings ^> Time ^& language ^> Language ^& region ^> the
echo language list should now contain the "WI speech input" profile.
echo Use Win+Space to switch to it, then run:  test\feed-text.ps1
pause
