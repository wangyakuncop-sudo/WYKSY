# Verify the speech overlay is click-through (WS_EX_TRANSPARENT) after a dictation.
$ErrorActionPreference = 'Continue'

Add-Type -TypeDefinition @'
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Text;

public static class OverlayProbe
{
    public delegate bool EnumProc(IntPtr h, IntPtr l);

    [StructLayout(LayoutKind.Sequential)]
    public struct KEYBDINPUT { public ushort wVk; public ushort wScan; public uint dwFlags; public uint time; public IntPtr dwExtraInfo; }

    [StructLayout(LayoutKind.Explicit, Size = 40)]
    public struct INPUT { [FieldOffset(0)] public uint type; [FieldOffset(8)] public KEYBDINPUT ki; }

    [DllImport("user32.dll")] public static extern uint SendInput(uint n, INPUT[] i, int size);
    [DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc cb, IntPtr l);
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
    [DllImport("user32.dll")] public static extern int GetWindowLong(IntPtr h, int i);
    [DllImport("user32.dll")] public static extern int GetClassName(IntPtr h, StringBuilder s, int n);
    [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
    [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
    [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr h, int cmd);
    [DllImport("user32.dll")] public static extern bool AttachThreadInput(uint a, uint b, bool f);
    [DllImport("kernel32.dll")] public static extern uint GetCurrentThreadId();

    public static void RightAlt(bool down)
    {
        var i = new INPUT[1];
        i[0].type = 1;
        i[0].ki.wVk = 0xA5;
        i[0].ki.wScan = 0x38;
        i[0].ki.dwFlags = 0x1u | (down ? 0u : 0x2u);
        SendInput(1, i, 40);
    }

    public static List<string> WindowsOf(uint pid)
    {
        var list = new List<string>();
        EnumWindows((h, l) =>
        {
            uint p;
            GetWindowThreadProcessId(h, out p);
            if (p == pid)
            {
                var cls = new StringBuilder(256);
                GetClassName(h, cls, 256);
                int ex = GetWindowLong(h, -20);
                list.Add("hwnd=" + h + " ex=0x" + ex.ToString("X8")
                         + " transparent=" + ((ex & 0x20) != 0)
                         + " visible=" + IsWindowVisible(h)
                         + " class=" + cls);
            }
            return true;
        }, IntPtr.Zero);
        return list;
    }
}
'@

$p = Start-Process powershell -ArgumentList @('-sta', '-NoProfile', '-ExecutionPolicy', 'Bypass',
    '-File', 'E:\WI\src\WI.Speech.Tsf\test\winforms-target.ps1') -PassThru
Start-Sleep -Seconds 3

$target = Get-Process -Id $p.Id
$hwnd = $target.MainWindowHandle
[void][OverlayProbe]::ShowWindow($hwnd, 9)

$wp = [uint32]0
[void][OverlayProbe]::GetWindowThreadProcessId($hwnd, [ref]$wp)
$fg = [OverlayProbe]::GetForegroundWindow()
$fp = [uint32]0
[void][OverlayProbe]::GetWindowThreadProcessId($fg, [ref]$fp)
$cur = [OverlayProbe]::GetCurrentThreadId()
[void][OverlayProbe]::AttachThreadInput($cur, $fp, $true)
[void][OverlayProbe]::AttachThreadInput($cur, $wp, $true)
[void][OverlayProbe]::SetForegroundWindow($hwnd)
Start-Sleep -Milliseconds 400
[void][OverlayProbe]::AttachThreadInput($cur, $wp, $false)
[void][OverlayProbe]::AttachThreadInput($cur, $fp, $false)

[OverlayProbe]::RightAlt($true)
Start-Sleep -Milliseconds 1300
[OverlayProbe]::RightAlt($false)

Start-Sleep -Milliseconds 2600

'--- WI windows ---'
[OverlayProbe]::WindowsOf([uint32](Get-Process WI).Id) | ForEach-Object { $_ }

'--- target content ---'
Get-Content (Join-Path $env:TEMP 'wi-tsf-target-len.txt') -ErrorAction SilentlyContinue

if (-not $target.HasExited) { $target.Kill() }
