@echo off
rem ============================================================================
rem  YY publish entry point: framework-dependent single file (win-x64)
rem  Usage: publish.cmd            -> dist\
rem         publish.cmd -o out\rel -> custom output dir
rem  ASCII only (cmd.exe parses .cmd in the OEM code page).
rem ============================================================================

setlocal

if exist "%USERPROFILE%\.dotnet\sdk" (
    set "DOTNET_ROOT=%USERPROFILE%\.dotnet"
    set "DOTNET_EXE=%USERPROFILE%\.dotnet\dotnet.exe"
) else (
    set "DOTNET_ROOT=C:\Program Files\dotnet"
    set "DOTNET_EXE=C:\Program Files\dotnet\dotnet.exe"
)

set DOTNET_CLI_TELEMETRY_OPTOUT=1
set DOTNET_NOLOGO=1

"%DOTNET_EXE%" publish "%~dp0src\voice\YY.App\YY.App.csproj" ^
    -c Release ^
    -r win-x64 ^
    -p:Platform=x64 ^
    -p:PublishSingleFile=true ^
    -p:SelfContained=false ^
    -p:DebugType=none ^
    -o "%~dp0dist" %*

exit /b %ERRORLEVEL%
