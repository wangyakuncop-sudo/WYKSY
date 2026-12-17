# TSF profile switch helper for the S1/S2 spike (ASCII only).
#   status : print the currently active keyboard profile
#   on     : activate the WI profile (default flags = TF_IPPMF_FORSESSION)
#   off    : deactivate the WI profile
#   prev   : activate the profile saved by the last "on"
param(
    [ValidateSet('status', 'on', 'off', 'prev')] [string]$Action = 'status',
    [uint32]$Flags = 0x20000000
)

$ErrorActionPreference = 'Stop'

$cs = @'
using System;
using System.Runtime.InteropServices;

public static class TsfCtl
{
    [StructLayout(LayoutKind.Sequential)]
    public struct PROFILE
    {
        public uint dwProfileType;
        public ushort langid;
        public Guid clsid;
        public Guid guidProfile;
        public Guid catid;
        public IntPtr hklSubstitute;
        public uint dwCaps;
        public IntPtr hkl;
        public uint dwFlags;
    }

    [ComImport, Guid("71c6e74c-0f28-11d8-a82a-00065b84435c"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    public interface IMgr
    {
        int ActivateProfile(uint dwProfileType, ushort langid, ref Guid clsid, ref Guid guidProfile, IntPtr hkl, uint dwFlags);
        int DeactivateProfile(uint dwProfileType, ushort langid, ref Guid clsid, ref Guid guidProfile, IntPtr hkl, uint dwFlags);
        int GetProfile(uint dwProfileType, ushort langid, ref Guid clsid, ref Guid guidProfile, IntPtr hkl, out PROFILE pProfile);
        void EnumProfiles(ushort langid, out IntPtr ppEnum);
        void ReleaseInputProcessor(ref Guid rclsid, uint dwFlags);
        void RegisterProfile(ref Guid rclsid, ushort langid, ref Guid guidProfile, IntPtr pchDesc, uint cchDesc,
                             IntPtr pchIconFile, uint cchFile, uint uIconIndex, IntPtr hkl,
                             uint dwPreferredLayout, int bEnabledByDefault, uint dwFlags);
        void UnregisterProfile(ref Guid rclsid, ushort langid, ref Guid guidProfile, uint dwFlags);
        int GetActiveProfile(ref Guid catid, out PROFILE pProfile);
    }

    private static IMgr _mgr;

    public static IMgr Mgr()
    {
        if (_mgr == null)
        {
            Type t = Type.GetTypeFromCLSID(new Guid("33c53a50-f456-4884-b049-85fd643ecfed"));
            _mgr = (IMgr)Activator.CreateInstance(t);
        }
        return _mgr;
    }

    public static string ActiveProfile()
    {
        Guid cat = new Guid("34745c63-b2f0-4784-8b67-5e12c8701a31");
        PROFILE p;
        int hr = Mgr().GetActiveProfile(ref cat, out p);
        if (hr != 0) return "HRESULT 0x" + hr.ToString("X8");
        return string.Format("type={0} langid=0x{1:X4} clsid={2} profile={3} catid={4}",
                             p.dwProfileType, p.langid, p.clsid, p.guidProfile, p.catid);
    }

    // "clsid|profileGuid|langid" - machine readable, used to restore the previous profile
    public static string ActivePipe()
    {
        Guid cat = new Guid("34745c63-b2f0-4784-8b67-5e12c8701a31");
        PROFILE p;
        int hr = Mgr().GetActiveProfile(ref cat, out p);
        if (hr != 0) return string.Empty;
        return p.clsid.ToString() + "|" + p.guidProfile.ToString() + "|" + p.langid.ToString();
    }

    public static string Activate(uint flags, string clsid, string profile)
    {
        Guid c = new Guid(clsid);
        Guid g = new Guid(profile);
        int hr = Mgr().ActivateProfile(1, 0x0804, ref c, ref g, IntPtr.Zero, flags);
        return "0x" + hr.ToString("X8");
    }

    public static string Deactivate(uint flags, string clsid, string profile)
    {
        Guid c = new Guid(clsid);
        Guid g = new Guid(profile);
        int hr = Mgr().DeactivateProfile(1, 0x0804, ref c, ref g, IntPtr.Zero, flags);
        return "0x" + hr.ToString("X8");
    }
}
'@

Add-Type -TypeDefinition $cs -Language CSharp

$clsid  = '7a0f2c11-3b7d-4e52-9a61-1d2e4f8c7b90'
$profile = '6b1e9a74-2c58-4f03-8d6b-3a9f5e7c1d42'
$stateFile = Join-Path $env:LOCALAPPDATA 'WI\tsf-prev-profile.txt'

switch ($Action) {
    'status' {
        Write-Host ("active: " + [TsfCtl]::ActiveProfile())
        $tip = 'HKLM:\SOFTWARE\Microsoft\CTF\TIP\{' + $clsid + '}'
        Write-Host ("registered: " + (Test-Path $tip))
        if (Test-Path $stateFile) { Write-Host ("saved previous: " + (Get-Content $stateFile -Raw).Trim()) }
    }
    'on' {
        $prev = [TsfCtl]::ActivePipe()
        if ($prev) { Set-Content -Path $stateFile -Value $prev -Encoding ASCII }
        Write-Host ("before:   " + [TsfCtl]::ActiveProfile())
        Write-Host ("activate: " + [TsfCtl]::Activate($Flags, $clsid, $profile))
        Write-Host ("after:    " + [TsfCtl]::ActiveProfile())
    }
    'off' {
        Write-Host ("deactivate: " + [TsfCtl]::Deactivate($Flags, $clsid, $profile))
        if (Test-Path $stateFile) {
            $parts = (Get-Content $stateFile -Raw).Trim() -split '\|'
            if ($parts.Count -ge 2) {
                Write-Host ("restore:    " + [TsfCtl]::Activate($Flags, $parts[0], $parts[1]))
            }
        }
        Write-Host ("after:      " + [TsfCtl]::ActiveProfile())
    }
    'prev' {
        if (-not (Test-Path $stateFile)) { Write-Host 'no saved profile'; break }
        Write-Host ("saved: " + (Get-Content $stateFile -Raw).Trim())
    }
}
