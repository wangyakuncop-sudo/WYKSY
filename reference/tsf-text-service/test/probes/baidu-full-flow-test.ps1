# Baidu page injection test (ASCII only).
$ErrorActionPreference = "Continue"
Add-Type -AssemblyName UIAutomationClient
Add-Type -AssemblyName UIAutomationTypes

$root = [System.Windows.Automation.AutomationElement]::RootElement
$all = $root.FindAll([System.Windows.Automation.TreeScope]::Children, [System.Windows.Automation.Condition]::TrueCondition)

# NOTE: never put CJK literals in a .ps1 -- PowerShell reads it in the OEM code page and
# the match silently fails. Match on process + class + a visible title instead.
$edgePid = (Get-Process msedge -ErrorAction SilentlyContinue | Select-Object -First 1).Id
$win = $null
for ($i = 0; $i -lt $all.Count; $i++) {
    $w = $all[$i]
    if ($w.Current.ClassName -eq "Chrome_WidgetWin_1" -and
        $w.Current.Name.Length -gt 0 -and
        $w.Current.Name -like "*Microsoft*Edge*") { $win = $w; $edgePid = $w.Current.ProcessId; break }
}
if (-not $win) { "baidu window not found"; exit 1 }

$hwnd = [IntPtr]$win.Current.NativeWindowHandle
$procId = $win.Current.ProcessId
"window=[" + $win.Current.Name + "] pid=$procId hwnd=$hwnd"

Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
using System.Text;
public static class BF
{
    [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
    [StructLayout(LayoutKind.Sequential)] public struct GUI { public int cbSize; public uint flags; public IntPtr active, focus, capture, menu, move, caret; public RECT rc; }
    [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
    [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr h, int c);
    [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, ref uint p);
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, IntPtr p);
    [DllImport("kernel32.dll")] public static extern uint GetCurrentThreadId();
    [DllImport("user32.dll")] public static extern bool AttachThreadInput(uint a, uint b, bool f);
    [DllImport("user32.dll")] public static extern bool GetGUIThreadInfo(uint tid, ref GUI g);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern int GetClassName(IntPtr h, StringBuilder s, int n);
    public static string FocusClass(IntPtr hwnd) {
        uint tid = GetWindowThreadProcessId(hwnd, IntPtr.Zero);
        var g = new GUI(); g.cbSize = Marshal.SizeOf(typeof(GUI));
        if (!GetGUIThreadInfo(tid, ref g)) return "no-info";
        var sb = new StringBuilder(256); GetClassName(g.focus, sb, 256);
        return sb.ToString();
    }
}
'@

[void][BF]::ShowWindow($hwnd, 9)
$wp = [uint32]0
[void][BF]::GetWindowThreadProcessId($hwnd, [ref]$wp)
$fg = [BF]::GetForegroundWindow()
$fp = [uint32]0
[void][BF]::GetWindowThreadProcessId($fg, [ref]$fp)
$cur = [BF]::GetCurrentThreadId()
[void][BF]::AttachThreadInput($cur, $fp, $true)
[void][BF]::AttachThreadInput($cur, $wp, $true)
[void][BF]::SetForegroundWindow($hwnd)
Start-Sleep -Milliseconds 600
[void][BF]::AttachThreadInput($cur, $wp, $false)
[void][BF]::AttachThreadInput($cur, $fp, $false)
"foreground ok: " + ([BF]::GetForegroundWindow() -eq $hwnd)

# The address bar is also an Edit control, so search only inside the page Document.
$docCond = New-Object System.Windows.Automation.PropertyCondition([System.Windows.Automation.AutomationElement]::ControlTypeProperty, [System.Windows.Automation.ControlType]::Document)
$doc = $win.FindFirst([System.Windows.Automation.TreeScope]::Descendants, $docCond)
if (-not $doc) { "document not found"; exit 1 }
$editCond = New-Object System.Windows.Automation.PropertyCondition([System.Windows.Automation.AutomationElement]::ControlTypeProperty, [System.Windows.Automation.ControlType]::Edit)
$edit = $doc.FindFirst([System.Windows.Automation.TreeScope]::Descendants, $editCond)
if (-not $edit) { "page search box not found"; exit 1 }
$edit.SetFocus()
Start-Sleep -Milliseconds 600
"focus before inject: " + [BF]::FocusClass($hwnd)

# Real flow: hold right Alt like a user would; the app locks this window as target.
Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class RT
{
    [StructLayout(LayoutKind.Sequential)] public struct KEYBDINPUT { public ushort wVk; public ushort wScan; public uint dwFlags; public uint time; public IntPtr dwExtraInfo; }
    [StructLayout(LayoutKind.Explicit, Size = 40)] public struct INPUT { [FieldOffset(0)] public uint type; [FieldOffset(8)] public KEYBDINPUT ki; }
    [DllImport("user32.dll", SetLastError = true)] public static extern uint SendInput(uint n, INPUT[] i, int size);
    public static void RightAlt(bool down) { var i = new INPUT[1]; i[0].type = 1; i[0].ki.wVk = 0xA5; i[0].ki.wScan = 0x38; i[0].ki.dwFlags = 0x1u | (down ? 0u : 0x2u); SendInput(1, i, 40); }
}
'@

$log = Join-Path $env:LOCALAPPDATA "WI\logs\wi.log"
$n0 = (Get-Content $log -Encoding UTF8).Count

[RT]::RightAlt($true)
Start-Sleep -Milliseconds 1800
[RT]::RightAlt($false)
Start-Sleep -Seconds 7

"--- app log ---"
$all = Get-Content $log -Encoding UTF8
if ($all.Count -gt $n0) { $all[$n0..($all.Count-1)] | Select-String -Pattern "语音|TextInject" | ForEach-Object { $_.Line } } else { "no new log" }
"focus after inject:  " + [BF]::FocusClass($hwnd)

$vp = $edit.GetCurrentPattern([System.Windows.Automation.ValuePattern]::Pattern)
$v = $vp.Current.Value
$len = 0
if ($v) { $len = $v.Length }
"length=$len value=[$v]"