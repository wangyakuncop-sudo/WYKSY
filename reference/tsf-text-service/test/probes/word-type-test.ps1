# End-to-end: activate Word, focus the _WwG document, type, read back via TextPattern.
$ErrorActionPreference = "Continue"
Add-Type -AssemblyName UIAutomationClient
Add-Type -AssemblyName UIAutomationTypes
Add-Type @'
using System;
using System.Runtime.InteropServices;
public static class WT
{
    [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
    [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr h, int c);
    [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint p);
    [StructLayout(LayoutKind.Sequential)] public struct KEYBDINPUT { public ushort wVk; public ushort wScan; public uint dwFlags; public uint time; public IntPtr dwExtraInfo; }
    [StructLayout(LayoutKind.Explicit, Size = 40)] public struct INPUT { [FieldOffset(0)] public uint type; [FieldOffset(8)] public KEYBDINPUT ki; }
    [DllImport("user32.dll", SetLastError = true)] public static extern uint SendInput(uint n, INPUT[] i, int size);
    [DllImport("user32.dll")] public static extern IntPtr GetMessageExtraInfo();
    public static bool Type(string text)
    {
        var extra = GetMessageExtraInfo();
        foreach (var ch in text)
        {
            var a = new INPUT[2];
            a[0].type = 1; a[0].ki.wScan = ch; a[0].ki.dwFlags = 0x0004; a[0].ki.dwExtraInfo = extra;
            a[1].type = 1; a[1].ki.wScan = ch; a[1].ki.dwFlags = 0x0004 | 0x0002; a[1].ki.dwExtraInfo = extra;
            if (SendInput(2, a, 40) != 2) return false;
        }
        return true;
    }
}
'@

$root = [System.Windows.Automation.AutomationElement]::RootElement
$all = $root.FindAll([System.Windows.Automation.TreeScope]::Children, [System.Windows.Automation.Condition]::TrueCondition)
$win = $null
for ($i = 0; $i -lt $all.Count; $i++) { if ($all[$i].Current.ProcessId -eq 10308) { $win = $all[$i]; break } }
if (-not $win) { "Word not found"; exit 1 }
$hwnd = [IntPtr]$win.Current.NativeWindowHandle
"window hwnd=" + $hwnd

[void][WT]::ShowWindow($hwnd, 9)
[void][WT]::SetForegroundWindow($hwnd)
Start-Sleep -Milliseconds 600
"foreground is Word: " + ([WT]::GetForegroundWindow() -eq $hwnd)

# the body: _WwG document
$docCond = New-Object System.Windows.Automation.AndCondition(
    (New-Object System.Windows.Automation.PropertyCondition([System.Windows.Automation.AutomationElement]::ControlTypeProperty, [System.Windows.Automation.ControlType]::Document)),
    (New-Object System.Windows.Automation.PropertyCondition([System.Windows.Automation.AutomationElement]::ClassNameProperty, "_WwG")))
$body = $win.FindFirst([System.Windows.Automation.TreeScope]::Descendants, $docCond)
if (-not $body) { "body _WwG not found"; exit 1 }
"body: cls=" + $body.Current.ClassName + " name=[" + $body.Current.Name + "] kbdFocus=" + $body.Current.HasKeyboardFocus

$tp = $body.GetCurrentPattern([System.Windows.Automation.TextPattern]::Pattern)
$before = $tp.DocumentRange.GetText(2000)
"before: len=" + $before.Length + " tail=[" + $before.Substring([Math]::Max(0, $before.Length - 20)).Replace("`r","\r").Replace("`n","\n") + "]"

$body.SetFocus()
Start-Sleep -Milliseconds 500
"kbdFocus after SetFocus: " + $body.Current.HasKeyboardFocus

"--- typing ---"
[void][WT]::Type("WI-WORD-PROBE")
Start-Sleep -Milliseconds 900

$after = $body.GetCurrentPattern([System.Windows.Automation.TextPattern]::Pattern).DocumentRange.GetText(2000)
"after:  len=" + $after.Length + " grew=" + ($after.Length -gt $before.Length)
if ($after.Length -gt $before.Length) { "tail=[" + $after.Substring($before.Length).Replace("`r","\r").Replace("`n","\n") + "]" }