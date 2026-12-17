# Elevated registration pointing at the tagged v3 DLL (ASCII only).
$ErrorActionPreference = 'Continue'
$log = Join-Path $env:TEMP 'wi-tsf-register-v3.log'
"start $(Get-Date -Format o)" | Out-File $log -Encoding ASCII

$dll = 'E:\WI\src\WI.Speech.Tsf\build\x64-v3\WI.Speech.Tsf-v3.dll'
if (-not (Test-Path $dll)) { "missing dll: $dll" | Out-File $log -Append -Encoding ASCII; exit 1 }

$inproc = 'HKLM:\SOFTWARE\Classes\CLSID\{7a0f2c11-3b7d-4e52-9a61-1d2e4f8c7b90}\InprocServer32'
Set-ItemProperty -Path $inproc -Name '(default)' -Value $dll -ErrorAction SilentlyContinue

$p = Start-Process -FilePath "$env:SystemRoot\System32\regsvr32.exe" -ArgumentList @('/s', $dll) -Wait -PassThru
"regsvr32 exit=$($p.ExitCode)" | Out-File $log -Append -Encoding ASCII

Set-ItemProperty -Path $inproc -Name '(default)' -Value $dll -ErrorAction SilentlyContinue
"(default)=" + (Get-ItemProperty $inproc).'(default)' | Out-File $log -Append -Encoding ASCII
"TIP key=" + (Test-Path 'HKLM:\SOFTWARE\Microsoft\CTF\TIP\{7a0f2c11-3b7d-4e52-9a61-1d2e4f8c7b90}') | Out-File $log -Append -Encoding ASCII
"done $(Get-Date -Format o)" | Out-File $log -Append -Encoding ASCII
