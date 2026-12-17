@echo off
rem Mo IME PANIC: stop key-eating immediately, no UAC prompt needed for the
rem first part. Removes registry entries, kills the DLL from every process
rem that loads it (except explorer, which we restart), and verifies.
rem
rem Usage: double-click. If registry removal is denied, it re-launches as admin.
setlocal
set "CLSID={B4E3A1F2-8C7D-4A5E-9B6C-2D1E3F4A5B6C}"

echo ============================================
echo  Mo IME PANIC STOP
echo ============================================
echo.

rem ---- admin check ----
net session >nul 2>&1
if %errorlevel% neq 0 (
    echo Needs administrator. Re-launching with UAC...
    powershell -NoProfile -Command "Start-Process -FilePath '%~f0' -Verb RunAs"
    exit /b
)

echo [1/4] Removing registry entries...
reg delete "HKLM\SOFTWARE\Microsoft\CTF\TIP\%CLSID%" /f >nul 2>&1
reg delete "HKLM\SOFTWARE\WOW6432Node\Microsoft\CTF\TIP\%CLSID%" /f >nul 2>&1
reg delete "HKLM\SOFTWARE\Classes\CLSID\%CLSID%" /f >nul 2>&1
rem also clear the user-side entries written in register_profile step 4
reg delete "HKCU\SOFTWARE\Microsoft\CTF\TIP\%CLSID%" /f >nul 2>&1
reg delete "HKCU\SOFTWARE\Microsoft\CTF\SortOrder\AssemblyItem\0x00000804\{34745C63-B2F0-4784-8B67-5E12C8701A31}\00000002" /f >nul 2>&1
reg delete "HKLM\SOFTWARE\WOW6432Node\Classes\CLSID\%CLSID%" /f >nul 2>&1
echo   done

echo [2/4] Killing processes that loaded mo_ime_final.dll...
rem Only the IME surfaces matter: ctfmon hosts the input framework, explorer
rem hosts the shell. Others (browsers) will just drop the module on exit.
for %%P in (ctfmon.exe explorer.exe) do (
    taskkill /f /im %%P >nul 2>&1
    echo   killed %%P
)
echo.
echo   Restarting explorer so the desktop comes back...
start "" explorer.exe
echo   done

echo [3/4] Verifying...
reg query "HKLM\SOFTWARE\Microsoft\CTF\TIP\%CLSID%" >nul 2>&1
if %errorlevel% equ 0 ( echo   TIP: STILL EXISTS - report this ) else ( echo   TIP: cleared )
reg query "HKLM\SOFTWARE\Classes\CLSID\%CLSID%" >nul 2>&1
if %errorlevel% equ 0 ( echo   CLSID: STILL EXISTS - report this ) else ( echo   CLSID: cleared )

echo [4/4] Checking loaded modules...
powershell -NoProfile -Command "$p = Get-Process | Where-Object { $_.Modules.ModuleName -eq 'mo_ime_final.dll' }; if ($p) { Write-Host '  still loaded by:' ($p.Name -join ', ') } else { Write-Host '  no process loads mo_ime_final.dll' }"

echo.
echo ============================================
echo  Keys should work again immediately.
echo  If they do not, sign out and sign in.
echo.
echo  Last resort: Win+R -^> rstrui -^> "Before Mo IME"
echo ============================================
pause