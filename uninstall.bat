@echo off
rem Mo IME uninstall: let the DLL unregister itself (removes every entry its
rem DllRegisterServer wrote), then verify. The DLL file is left in place.
rem Usage: double-click, click Yes on UAC.
net session >nul 2>&1
if %errorlevel% neq 0 (
    powershell -NoProfile -Command "Start-Process -FilePath '%~f0' -Verb RunAs"
    exit /b
)
set "DLL=E:\WYKSY\build\mo_ime_v2.dll"
set "CLSID={B4E3A1F2-8C7D-4A5E-9B6C-2D1E3F4A5B6C}"

echo ============================================
echo  Mo IME uninstall
echo ============================================
echo.

echo [1/3] Unregistering via DllUnregisterServer...
rem DllUnregisterServer calls ITfInputProcessorProfiles::RemoveLanguageProfile
rem + Unregister, which removes every entry DllRegisterServer created. Deleting
rem only the two obvious keys by hand can leave the IME half-registered.
if exist "%DLL%" (
    powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0reg_helper.ps1" -Action unregister -Dll "%DLL%"
) else (
    echo   DLL not found, skipping - cleaning registry by hand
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
echo Done. The DLL is left at %DLL%
echo To fully remove, delete E:\WYKSY after this.
pause
