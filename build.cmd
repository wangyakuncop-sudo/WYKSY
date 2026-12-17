@echo off
rem ============================================================================
rem  YY build entry point (ASCII only: cmd.exe parses .cmd in the OEM code page)
rem
rem  The dotnet.exe on PATH has no sdk\ folder; the SDK lives in
rem  %USERPROFILE%\.dotnet\sdk\<version>, so DOTNET_ROOT must be set explicitly.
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

"%DOTNET_EXE%" %*
exit /b %ERRORLEVEL%
