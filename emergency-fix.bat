@echo off
rem Mo IME emergency unregister: remove every registry entry so the broken
rem input method stops eating keys. Run this, then sign out and sign in.
rem Usage: double-click, click Yes on UAC.
net session >nul 2>&1
if %errorlevel% neq 0 (
    powershell -NoProfile -Command "Start-Process -FilePath '%~f0' -Verb RunAs"
    exit /b
)
set "CLSID={B4E3A1F2-8C7D-4A5E-9B6C-2D1E3F4A5B6C}"

echo ============================================
echo  Mo IME emergency unregister
echo ============================================
echo.

echo [1/5] Deleting TIP entry...
reg delete "HKLM\SOFTWARE\Microsoft\CTF\TIP\%CLSID%" /f >nul 2>&1
reg delete "HKLM\SOFTWARE\WOW6432Node\Microsoft\CTF\TIP\%CLSID%" /f >nul 2>&1
echo   done

echo [2/5] Deleting CLSID entry...
reg delete "HKLM\SOFTWARE\Classes\CLSID\%CLSID%" /f >nul 2>&1
reg delete "HKLM\SOFTWARE\WOW6432Node\Classes\CLSID\%CLSID%" /f >nul 2>&1
reg delete "HKLM\SOFTWARE\Classes\WOW6432Node\CLSID\%CLSID%" /f >nul 2>&1
echo   done

echo [3/5] Deleting any TIP LanguageProfile leftovers...
for /f "tokens=*" %%K in ('reg query "HKLM\SOFTWARE\Microsoft\CTF\TIP" /s /f "Mo IME" 2^>nul ^| findstr /i "HKEY"') do (
    reg delete "%%K" /f >nul 2>&1
)
echo   done

echo [4/5] Deleting any CLSID that points at mo_ime.dll...
for /f "tokens=*" %%K in ('reg query "HKLM\SOFTWARE\Classes\CLSID" /s /f "mo_ime.dll" /d 2^>nul ^| findstr /i "InprocServer32"') do (
    set "KEY=%%K"
    setlocal enabledelayedexpansion
    set "PARENT=!KEY:\InprocServer32=!"
    reg delete "!PARENT!" /f >nul 2>&1
    endlocal
)
echo   done

echo [5/5] Verifying...
reg query "HKLM\SOFTWARE\Microsoft\CTF\TIP\%CLSID%" >nul 2>&1
if %errorlevel% equ 0 ( echo   TIP: STILL EXISTS ) else ( echo   TIP: cleared )
reg query "HKLM\SOFTWARE\Classes\CLSID\%CLSID%" >nul 2>&1
if %errorlevel% equ 0 ( echo   CLSID: STILL EXISTS ) else ( echo   CLSID: cleared )

echo.
echo ============================================
echo  IMPORTANT: sign out and sign in now.
echo  The IME stays loaded in this session until you do.
echo.
echo  If keys are still eaten after signing back in,
echo  run System Restore (Win+R -^> rstrui) and pick
echo  the "Before Mo IME" restore point.
echo ============================================
pause