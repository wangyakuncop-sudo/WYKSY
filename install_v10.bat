@echo off
rem Yumai install mo_ime_v10
setlocal
net session >nul 2>&1
if %errorlevel% neq 0 (
    powershell -NoProfile -WindowStyle Hidden -Command "Start-Process -FilePath '%~f0' -Verb RunAs -WindowStyle Hidden"
    exit /b
)
set "BUILD=E:\WYKSY\build"
set "OUT=mo_ime_v10"
set "DLL=%BUILD%\%OUT%.dll"
set "REG=%BUILD%\mo_reg.exe"
echo Yumai install %OUT%
if not exist "%DLL%" ( echo ERROR: %DLL% & pause & exit /b 1 )
"%REG%" unregister "%DLL%"
"%REG%" register "%DLL%"
"%REG%" list "%OUT%"
echo Done. Restart the apps listed above.
pause
