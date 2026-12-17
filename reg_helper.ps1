# Call DllRegisterServer / DllUnregisterServer on a COM DLL.
# Signature: no args, returns HRESULT (int32), stdcall.
# The delegate and P/Invoke are declared in C# because PowerShell cannot
# reliably infer the signature for GetDelegateForFunctionPointer.
#
# NOTE: keep this file pure ASCII. Windows PowerShell 5.1 reads .ps1 files as
# GBK when there is no BOM, which mangles non-ASCII comments and can swallow
# newlines - the script then fails to parse.
param(
    [ValidateSet('register', 'unregister')]
    [string]$Action = 'register',
    [Parameter(Mandatory = $true)]
    [string]$Dll
)

$ErrorActionPreference = 'Stop'

if (-not (Test-Path $Dll)) {
    Write-Host "  ERROR: DLL not found: $Dll"
    exit 1
}

$code = @"
using System;
using System.Runtime.InteropServices;

public static class MoReg {
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern IntPtr LoadLibraryW(string path);

    [DllImport("kernel32.dll", CharSet = CharSet.Ansi, SetLastError = true)]
    private static extern IntPtr GetProcAddress(IntPtr hModule, string name);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool FreeLibrary(IntPtr hModule);

    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    private delegate int RegDelegate();

    public static int Call(string path, string func) {
        IntPtr h = LoadLibraryW(path);
        if (h == IntPtr.Zero) return unchecked((int)0x80070000) | Marshal.GetLastWin32Error();
        try {
            IntPtr p = GetProcAddress(h, func);
            if (p == IntPtr.Zero) return unchecked((int)0x8007007F);
            RegDelegate fn = (RegDelegate)Marshal.GetDelegateForFunctionPointer(p, typeof(RegDelegate));
            return fn();
        } finally {
            FreeLibrary(h);
        }
    }
}
"@

try {
    Add-Type -TypeDefinition $code -ErrorAction Stop
} catch {
    Write-Host "  ERROR: Add-Type failed - $($_.Exception.Message)"
    exit 1
}

$func = if ($Action -eq 'register') { 'DllRegisterServer' } else { 'DllUnregisterServer' }
$hr = [MoReg]::Call($Dll, $func)

if ($hr -eq 0) {
    Write-Host "  OK: $func returned S_OK"
    exit 0
}

# $hr is a negative int32 for failure codes; reinterpret it as uint32 for display.
$u = [BitConverter]::ToUInt32([BitConverter]::GetBytes($hr), 0)
Write-Host ("  FAILED: $func returned 0x{0:X8}" -f $u)
switch ($u) {
    0x80040154 { Write-Host '    CLASS_E_CLASSNOTAVAILABLE - CLSID not registered' }
    0x80070005 { Write-Host '    E_ACCESSDENIED - need administrator rights' }
    0x80004005 { Write-Host '    E_FAIL - DllRegisterServer failed (check register_server / register_profile)' }
    0x8007007F { Write-Host '    ERROR_PROC_NOT_FOUND - export missing' }
}
exit 1
