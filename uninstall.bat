@echo off
rem Yumai IME uninstall: unregister the DLL currently recorded in the registry,
rem then verify and remove any leftover keys. No version number is hardcoded.
rem Usage: double-click, click Yes on UAC.
setlocal
net session >nul 2>&1
if %errorlevel% neq 0 (
    powershell -NoProfile -Command "Start-Process -FilePath '%~f0' -Verb RunAs"
    exit /b
)
set "BUILD=E:\WYKSY\build"
set "REG=%BUILD%\mo_reg.exe"
set "CLSID={B4E3A1F2-8C7D-4A5E-9B6C-2D1E3F4A5B6C}"

echo ============================================
echo  Yumai IME uninstall
echo ============================================
echo.
if not exist "%REG%" (
    echo ERROR: %REG% not found. Run "python build.py" first.
    pause
    exit /b 1
)

echo [1/3] Unregistering the DLL currently registered by the system...
rem mo_reg reads the InprocServer32 path from HKLM itself, so an installed
rem older version is unregistered correctly even if build\ has a newer DLL.
"%REG%" unregister
if errorlevel 1 (
    echo WARNING: DllUnregisterServer failed. Registry cleanup below still runs.
)

echo.
echo [2/3] Cleaning any leftover registry keys...
reg delete "HKLM\SOFTWARE\Microsoft\CTF\TIP\%CLSID%" /f >nul 2>&1
reg delete "HKLM\SOFTWARE\Classes\CLSID\%CLSID%" /f >nul 2>&1
echo   done

echo.
echo [3/3] Verifying...
reg query "HKLM\SOFTWARE\Microsoft\CTF\TIP\%CLSID%" >nul 2>&1
if %errorlevel% equ 0 ( echo   TIP: STILL EXISTS - report this ) else ( echo   TIP: cleared )
reg query "HKLM\SOFTWARE\Classes\CLSID\%CLSID%" >nul 2>&1
if %errorlevel% equ 0 ( echo   CLSID: STILL EXISTS - report this ) else ( echo   CLSID: cleared )

echo.
echo Done. Restart running apps so they drop the loaded DLL.
echo The files under E:\WYKSY are left in place.
pause