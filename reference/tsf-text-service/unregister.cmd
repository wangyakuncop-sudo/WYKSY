@echo off
rem Unregister the TSF text service. MUST run as Administrator.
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

if exist "%DLL64%" regsvr32 /s /u "%DLL64%"
if exist "%DLL32%" "%SystemRoot%\SysWOW64\regsvr32.exe" /s /u "%DLL32%"

echo Done.
pause
