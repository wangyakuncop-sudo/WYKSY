# Check whether a DLL is still locked, and if so, list every process holding it.
#
# TSF DLLs get injected into explorer.exe, ctfmon.exe, and any application the
# user has typed into. Unregistering does NOT unload them, so a rebuild fails
# with a bare "LNK1104: cannot open file" that says nothing about the cause.
# This script answers the actual question: who is holding it?
#
# Exit 0 = writable, exit 1 = locked (and the holders are printed).
#
# NOTE: keep this file pure ASCII. Windows PowerShell 5.1 reads .ps1 as GBK when
# there is no BOM, which mangles non-ASCII and can swallow newlines.
param(
    [Parameter(Mandatory = $true)]
    [string]$Dll
)

$ErrorActionPreference = 'Stop'

if (-not (Test-Path $Dll)) {
    Write-Host "  DLL not found, nothing to lock: $Dll"
    exit 0
}

# Probe by opening for write with no sharing - the same thing link.exe needs.
$locked = $false
try {
    $fs = [System.IO.File]::Open($Dll, 'Open', 'ReadWrite', 'None')
    $fs.Close()
} catch {
    $locked = $true
}

if (-not $locked) {
    Write-Host "  OK: file is writable"
    exit 0
}

Write-Host "  LOCKED - these processes are still loading it:"
$found = 0
foreach ($p in Get-Process) {
    try {
        foreach ($m in $p.Modules) {
            if ($m.FileName -eq $Dll) {
                Write-Host ("    " + $p.Name + " (pid " + $p.Id + ")")
                $found++
            }
        }
    } catch {
        # Access denied on protected processes is normal; skip them.
    }
}
if ($found -eq 0) {
    Write-Host "    (no owner found - could be a pending delete or AV scan)"
}
Write-Host ""
Write-Host "  Close the programs above, or reboot, then rerun build.py / install_vNN.bat."
exit 1