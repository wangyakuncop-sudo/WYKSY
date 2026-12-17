@echo off
rem Mo IME FULL CLEANUP: remove every trace of the input method so the system
rem goes back to a clean state. Run this, then sign out and sign in.
rem
rem Usage: double-click, click Yes on UAC.
setlocal
set "CLSID={B4E3A1F2-8C7D-4A5E-9B6C-2D1E3F4A5B6C}"
set "PROFILE={C5F4B2E3-9D8E-4B6F-A7C8-3E2D1F0A9B8C}"

net session >nul 2>&1
if %errorlevel% neq 0 (
    powershell -NoProfile -Command "Start-Process -FilePath '%~f0' -Verb RunAs"
    exit /b
)

echo ============================================
echo  Mo IME FULL CLEANUP
echo ============================================
echo.

echo [1/5] Removing HKLM registry entries...
reg delete "HKLM\SOFTWARE\Microsoft\CTF\TIP\%CLSID%" /f >nul 2>&1
reg delete "HKLM\SOFTWARE\WOW6432Node\Microsoft\CTF\TIP\%CLSID%" /f >nul 2>&1
reg delete "HKLM\SOFTWARE\Classes\CLSID\%CLSID%" /f >nul 2>&1
reg delete "HKLM\SOFTWARE\WOW6432Node\Classes\CLSID\%CLSID%" /f >nul 2>&1
reg delete "HKLM\SOFTWARE\Classes\WOW6432Node\CLSID\%CLSID%" /f >nul 2>&1
echo   done

echo [2/5] Removing HKCU registry entries...
reg delete "HKCU\SOFTWARE\Microsoft\CTF\TIP\%CLSID%" /f >nul 2>&1
reg delete "HKCU\SOFTWARE\Microsoft\CTF\SortOrder\AssemblyItem\0x00000804\{34745C63-B2F0-4784-8B67-5E12C8701A31}\00000002" /f >nul 2>&1
reg delete "HKCU\SOFTWARE\Microsoft\CTF\SortOrder\AssemblyItem\0x00000804\{34745C63-B2F0-4784-8B67-5E12C8701A31}\00000003" /f >nul 2>&1
reg delete "HKCU\SOFTWARE\Microsoft\CTF\SortOrder\AssemblyItem\0x00000804\{34745C63-B2F0-4784-8B67-5E12C8701A31}\00000004" /f >nul 2>&1
echo   done

echo [3/5] Removing CTF category registrations...
rem Categories live under HKLM\SOFTWARE\Microsoft\CTF\Category\<catguid>\<clsid>
for %%C in (
  {34745C63-B2F0-4784-8B67-5E12C8701A31}
  {A3F4CDED-B1E9-41EE-9CA6-7B4D0DE6CB0A}
) do (
  reg delete "HKLM\SOFTWARE\Microsoft\CTF\Category\%%C\%CLSID%" /f >nul 2>&1
)
reg query "HKLM\SOFTWARE\Microsoft\CTF\Category" /s /f "B4E3A1F2" 2>nul | findstr /i "HKEY" >nul
echo   done

echo [4/5] Killing processes that loaded mo_ime*.dll...
rem ctfmon hosts the input framework, explorer hosts the shell. Both must be
rem restarted for the DLL to actually unload.
for %%P in (ctfmon.exe explorer.exe) do (
    taskkill /f /im %%P >nul 2>&1
    echo   killed %%P
)
timeout /t 1 /nobreak >nul
start "" explorer.exe
echo   explorer restarted

echo [5/5] Verifying...
reg query "HKLM\SOFTWARE\Microsoft\CTF\TIP\%CLSID%" >nul 2>&1
if %errorlevel% equ 0 ( echo   TIP: STILL EXISTS - report this ) else ( echo   TIP: cleared )
reg query "HKLM\SOFTWARE\Classes\CLSID\%CLSID%" >nul 2>&1
if %errorlevel% equ 0 ( echo   CLSID: STILL EXISTS - report this ) else ( echo   CLSID: cleared )
powershell -NoProfile -Command "$p = Get-Process | Where-Object { try { $_.Modules.ModuleName -like 'mo_ime*' } catch { $false } }; if ($p) { Write-Host '  still loaded by:' ($p.Name -join ', ') } else { Write-Host '  no process loads mo_ime' }"

echo.
echo ============================================
echo  Cleanup done.
echo.
echo  IMPORTANT: sign out and sign in now.
echo  The DLL stays mapped inside already-running processes
echo  until the session ends.
echo.
echo  After signing back in, check:
echo    - cursor moves normally
echo    - Ctrl+Shift / Win+Space shows only the built-in IMEs
echo.
echo  The DLL files stay under E:\WYKSY\build and are harmless.
echo ============================================
pause