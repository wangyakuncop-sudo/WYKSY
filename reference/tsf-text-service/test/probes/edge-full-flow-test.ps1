# Verify the fallback injection path inside Edge/Chromium (ASCII only).
$ErrorActionPreference = "Continue"

$html = Join-Path $env:TEMP "wi-edge-target.html"
$body = "<html><head><meta charset=""utf-8""><title>WI Edge Target</title></head><body style=""margin:0;background:#111""><h3 style=""color:#eee"">WI Edge injection target</h3><textarea id=""box"" autofocus style=""width:900px;height:240px;font-size:16px"">typed:</textarea></body></html>"
Set-Content -Path $html -Value $body -Encoding UTF8

Start-Process msedge -ArgumentList @("--new-window", ("file:///" + ($html -replace "\\", "/")))
Start-Sleep -Seconds 5

Add-Type -AssemblyName UIAutomationClient
Add-Type -AssemblyName UIAutomationTypes
Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class EdgeWin
{
    [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
    [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr h, int c);
    [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, ref uint p);
    [DllImport("kernel32.dll")] public static extern uint GetCurrentThreadId();
    [DllImport("user32.dll")] public static extern bool AttachThreadInput(uint a, uint b, bool f);
    [StructLayout(LayoutKind.Sequential)] public struct KEYBDINPUT { public ushort wVk; public ushort wScan; public uint dwFlags; public uint time; public IntPtr dwExtraInfo; }
    [StructLayout(LayoutKind.Explicit, Size = 40)] public struct INPUT { [FieldOffset(0)] public uint type; [FieldOffset(8)] public KEYBDINPUT ki; }
    [DllImport("user32.dll", SetLastError = true)] public static extern uint SendInput(uint n, INPUT[] i, int size);
    public static void RightAlt(bool down) { var i = new INPUT[1]; i[0].type = 1; i[0].ki.wVk = 0xA5; i[0].ki.wScan = 0x38; i[0].ki.dwFlags = 0x1u | (down ? 0u : 0x2u); SendInput(1, i, 40); }
}
'@

$root = [System.Windows.Automation.AutomationElement]::RootElement
$all = $root.FindAll([System.Windows.Automation.TreeScope]::Children, [System.Windows.Automation.Condition]::TrueCondition)
$win = $null
foreach ($w in $all) {
    if ($w.Current.Name -like "*WI Edge Target*") { $win = $w; break }
}
if (-not $win) { "edge window not found"; exit 1 }

$hwnd = [IntPtr]$win.Current.NativeWindowHandle
$procId = $win.Current.ProcessId
"edge window: pid=$procId hwnd=$hwnd"

[void][EdgeWin]::ShowWindow($hwnd, 9)
$wp = 0; $wt = [EdgeWin]::GetWindowThreadProcessId($hwnd, [ref]$wp)
$fg = [EdgeWin]::GetForegroundWindow(); $fp = 0; $ft = [EdgeWin]::GetWindowThreadProcessId($fg, [ref]$fp)
$cur = [EdgeWin]::GetCurrentThreadId()
[void][EdgeWin]::AttachThreadInput($cur, $ft, $true); [void][EdgeWin]::AttachThreadInput($cur, $wt, $true)
[void][EdgeWin]::SetForegroundWindow($hwnd); Start-Sleep -Milliseconds 500
[void][EdgeWin]::AttachThreadInput($cur, $wt, $false); [void][EdgeWin]::AttachThreadInput($cur, $ft, $false)
"foreground ok: " + ([EdgeWin]::GetForegroundWindow() -eq $hwnd)

# 页面正文用 Document 元素，先给它焦点，避免焦点落在地址栏（上一轮就是这样）
$docCond = New-Object System.Windows.Automation.PropertyCondition([System.Windows.Automation.AutomationElement]::ControlTypeProperty, [System.Windows.Automation.ControlType]::Document)
$doc = $win.FindFirst([System.Windows.Automation.TreeScope]::Descendants, $docCond)
if (-not $doc) { "document element not found"; exit 1 }
$doc.SetFocus()
Start-Sleep -Milliseconds 300

# 地址栏也是 Edit，只在 Document 子树里找才是页面里的 textarea
$editCond = New-Object System.Windows.Automation.PropertyCondition([System.Windows.Automation.AutomationElement]::ControlTypeProperty, [System.Windows.Automation.ControlType]::Edit)
$edit = $doc.FindFirst([System.Windows.Automation.TreeScope]::Descendants, $editCond)
if ($edit) { $edit.SetFocus(); Start-Sleep -Milliseconds 400; "textarea focused: " + $edit.Current.ControlType.ProgrammaticName } else { "textarea not found in document" }

$wi = "E:\WI\tools\WI.Cli\bin\x64\Debug\net10.0-windows\wi.exe"
"--- full flow: hold right Alt (app locks this Edge window as target) ---"
[EdgeWin]::RightAlt($true); Start-Sleep -Milliseconds 1600; [EdgeWin]::RightAlt($false); Start-Sleep -Seconds 6; ""
"--- read back ---"
$value = ""
if ($edit) {
    $vp = $edit.GetCurrentPattern([System.Windows.Automation.ValuePattern]::Pattern)
    $value = $vp.Current.Value
}
$len = 0
if ($value) { $len = $value.Length }
"length=" + $len
"value=[" + $value + "]"