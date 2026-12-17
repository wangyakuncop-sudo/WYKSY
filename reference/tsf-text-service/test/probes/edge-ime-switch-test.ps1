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
"--- simulate our flow: activate TIP, then restore (this is what the app does) ---"
& powershell -NoProfile -ExecutionPolicy Bypass -File "E:\WI\src\WI.Speech.Tsf\test\tsf-switch.ps1" -Action on 2>&1 | Select-Object -Last 2
Start-Sleep -Milliseconds 800
& powershell -NoProfile -ExecutionPolicy Bypass -File "E:\WI\src\WI.Speech.Tsf\test\tsf-switch.ps1" -Action off 2>&1 | Select-Object -Last 2
Start-Sleep -Milliseconds 500

"--- inject (type path) ---"
& $wi speech inject "edge inject test 123" --pid $procId 2>&1 | ForEach-Object { $_.ToString() }
Start-Sleep -Milliseconds 800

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