# Elevated registration for the tagged v2 DLL (ASCII only).
# 1) point InprocServer32 at the new file  2) run regsvr32 for the TSF profile keys
$ErrorActionPreference = 'Continue'
$log = Join-Path $env:TEMP 'wi-tsf-register-v2.log'
"start $(Get-Date -Format o)" | Out-File $log -Encoding ASCII

$dll = 'E:\WI\src\WI.Speech.Tsf\build\x64-v2\WI.Speech.Tsf-v2.dll'
if (-not (Test-Path $dll)) { "missing dll" | Out-File $log -Append -Encoding ASCII; exit 1 }

$inproc = 'HKLM:\SOFTWARE\Classes\CLSID\{7a0f2c11-3b7d-4e52-9a61-1d2e4f8c7b90}\InprocServer32'
try {
    Set-ItemProperty -Path $inproc -Name '(default)' -Value $dll -ErrorAction Stop
    "direct-set ok" | Out-File $log -Append -Encoding ASCII
} catch {
    "direct-set failed: $_" | Out-File $log -Append -Encoding ASCII
}

$out = & "$env:SystemRoot\System32\regsvr32.exe" /s $dll 2>&1
"regsvr32 exit=$LASTEXITCODE out=$out" | Out-File $log -Append -Encoding ASCII

"(default)=" + (Get-ItemProperty $inproc).'(default)' | Out-File $log -Append -Encoding ASCII
"done $(Get-Date -Format o)" | Out-File $log -Append -Encoding ASCII
