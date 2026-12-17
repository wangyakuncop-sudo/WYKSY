# Install the TSF text service into a stable per-user path and register it (ASCII only).
#
#   powershell -ExecutionPolicy Bypass -File install.ps1
#   powershell -ExecutionPolicy Bypass -File install.ps1 -Dll <path to a specific build>
#
# Versioned directory instead of one fixed path: a loaded DLL cannot be overwritten and the OS
# keeps the old image mapped until every process using it exits. Copying into
# %LOCALAPPDATA%\WI\tsf\<stamp>\ and repointing InprocServer32 lets upgrades happen anyway.
param([string]$Dll = '')

$ErrorActionPreference = 'Stop'

if ([string]::IsNullOrWhiteSpace($Dll)) {
    $found = Get-ChildItem 'E:\WI\src\WI.Speech.Tsf\build' -Directory -ErrorAction SilentlyContinue |
        Where-Object { $_.Name -like 'x64*' } |
        ForEach-Object { Get-ChildItem $_.FullName -Filter 'WI.Speech.Tsf*.dll' -ErrorAction SilentlyContinue } |
        Sort-Object LastWriteTime -Descending |
        Select-Object -First 1
    if (-not $found) { throw 'no built DLL found under src\WI.Speech.Tsf\build; run build.cmd first' }
    $Dll = $found.FullName
}

if (-not (Test-Path $Dll)) { throw "dll not found: $Dll" }

$stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
$root = Join-Path $env:LOCALAPPDATA 'WI\tsf'
$dir = Join-Path $root $stamp
New-Item -ItemType Directory -Force -Path $dir | Out-Null

$target = Join-Path $dir 'WI.Speech.Tsf.dll'
Copy-Item -LiteralPath $Dll -Destination $target -Force
"copied: $Dll -> $target"

$state = [ordered]@{
    installedAt = (Get-Date).ToString('o')
    dll         = $target
    source      = $Dll
    size        = (Get-Item $target).Length
    arch        = 'x64'
}
$state | ConvertTo-Json | Set-Content -Path (Join-Path $root 'install.json') -Encoding ASCII

# keep at most 3 versions
Get-ChildItem $root -Directory | Sort-Object Name -Descending | Select-Object -Skip 3 | ForEach-Object {
    Remove-Item $_.FullName -Recurse -Force -ErrorAction SilentlyContinue
}

# elevated step: repoint InprocServer32 + regsvr32 (GUI-subsystem exe -> must use -Wait)
$elevated = Join-Path $env:TEMP 'wi-tsf-install-elevated.ps1'
$template = @'
$ErrorActionPreference = 'Continue'
$inproc = 'HKLM:\SOFTWARE\Classes\CLSID\{7a0f2c11-3b7d-4e52-9a61-1d2e4f8c7b90}\InprocServer32'
$target = '__TARGET__'
Set-ItemProperty -Path $inproc -Name '(default)' -Value $target -ErrorAction SilentlyContinue
$proc = Start-Process -FilePath "$env:SystemRoot\System32\regsvr32.exe" -ArgumentList @('/s', $target) -Wait -PassThru
Set-ItemProperty -Path $inproc -Name '(default)' -Value $target -ErrorAction SilentlyContinue
'regsvr32 exit=' + $proc.ExitCode
'(default)=' + (Get-ItemProperty $inproc).'(default)'
'TIP key=' + (Test-Path 'HKLM:\SOFTWARE\Microsoft\CTF\TIP\{7a0f2c11-3b7d-4e52-9a61-1d2e4f8c7b90}')
'@
$content = $template.Replace('__TARGET__', $target)
[System.IO.File]::WriteAllText($elevated, $content, [System.Text.Encoding]::ASCII)

$proc2 = Start-Process -FilePath 'powershell.exe' -ArgumentList @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $elevated) -Verb RunAs -PassThru -Wait
"elevated exit=$($proc2.ExitCode)"
"installed: $target"
'restart WI (or log off/on) so already-loaded processes pick up the new build'