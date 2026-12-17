# Silently elevated registration of a tagged build (ASCII only).
#   powershell -File register-elevated.ps1 -Tag v4
param([string]$Tag = 'v4')

$ErrorActionPreference = 'Continue'
$log = Join-Path $env:TEMP ("wi-tsf-register-" + $Tag + ".log")
"start $(Get-Date -Format o) tag=$Tag" | Out-File $log -Encoding ASCII

$dll = "E:\WI\src\WI.Speech.Tsf\build\x64-$Tag\WI.Speech.Tsf-$Tag.dll"
if (-not (Test-Path $dll)) { "missing dll: $dll" | Out-File $log -Append -Encoding ASCII; exit 1 }

$inproc = 'HKLM:\SOFTWARE\Classes\CLSID\{7a0f2c11-3b7d-4e52-9a61-1d2e4f8c7b90}\InprocServer32'
Set-ItemProperty -Path $inproc -Name '(default)' -Value $dll -ErrorAction SilentlyContinue

$p = Start-Process -FilePath "$env:SystemRoot\System32\regsvr32.exe" -ArgumentList @('/s', $dll) -Wait -PassThru
"regsvr32 exit=$($p.ExitCode)" | Out-File $log -Append -Encoding ASCII

Set-ItemProperty -Path $inproc -Name '(default)' -Value $dll -ErrorAction SilentlyContinue
"(default)=" + (Get-ItemProperty $inproc).'(default)' | Out-File $log -Append -Encoding ASCII
"done $(Get-Date -Format o)" | Out-File $log -Append -Encoding ASCII
