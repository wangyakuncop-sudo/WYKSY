# Silent elevated uninstall of the experimental TIP (ASCII only).
$ErrorActionPreference = 'Continue'
$log = Join-Path $env:TEMP 'wi-tsf-unregister.log'
"start $(Get-Date -Format o)" | Out-File $log -Encoding ASCII

$dlls = @(
    'E:\WI\src\WI.Speech.Tsf\build\x64-v2\WI.Speech.Tsf-v2.dll',
    'E:\WI\src\WI.Speech.Tsf\build\x64\WI.Speech.Tsf.dll',
    'E:\WI\src\WI.Speech.Tsf\build\x86\WI.Speech.Tsf.dll'
)

foreach ($d in $dlls) {
    if (Test-Path $d) {
        Start-Process -FilePath "$env:SystemRoot\System32\regsvr32.exe" -ArgumentList @('/s', '/u', $d) -Wait
    }
}

$clsid = '{7a0f2c11-3b7d-4e52-9a61-1d2e4f8c7b90}'
"TIP key exists=" + (Test-Path "HKLM:\SOFTWARE\Microsoft\CTF\TIP\$clsid") | Out-File $log -Append -Encoding ASCII
"CLSID key exists=" + (Test-Path "HKLM:\SOFTWARE\Classes\CLSID\$clsid") | Out-File $log -Append -Encoding ASCII
"done $(Get-Date -Format o)" | Out-File $log -Append -Encoding ASCII
