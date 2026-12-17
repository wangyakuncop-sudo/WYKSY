# Can we force focus into the "readonly" Textfield of Google Translate and type?
$ErrorActionPreference = "Continue"
Add-Type -AssemblyName UIAutomationClient
Add-Type -AssemblyName UIAutomationTypes
Add-Type @'
using System;
using System.Runtime.InteropServices;
public static class TT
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
for ($i = 0; $i -lt $all.Count; $i++) { if ($all[$i].Current.ProcessId -eq 1596) { $win = $all[$i]; break } }
if (-not $win) { "edge window not found"; exit 1 }
$hwnd = [IntPtr]$win.Current.NativeWindowHandle
"window hwnd=" + $hwnd

# bring Edge to the foreground (this test needs a real foreground window)
[void][TT]::ShowWindow($hwnd, 9)
[void][TT]::SetForegroundWindow($hwnd)
Start-Sleep -Milliseconds 500
"foreground now: " + ([TT]::GetForegroundWindow() -eq $hwnd)

$cond = New-Object System.Windows.Automation.PropertyCondition([System.Windows.Automation.AutomationElement]::ControlTypeProperty, [System.Windows.Automation.ControlType]::Edit)
$edits = $win.FindAll([System.Windows.Automation.TreeScope]::Descendants, $cond)
$box = $null
foreach ($e in $edits) { if ($e.Current.ClassName -eq "Textfield") { $box = $e } }
if (-not $box) { "Textfield not found"; exit 1 }

$vp = $box.GetCurrentPattern([System.Windows.Automation.ValuePattern]::Pattern)
$before = $vp.Current.Value
"before: readonly=" + $vp.Current.IsReadOnly + " value=[" + $before + "]"

$box.SetFocus()
Start-Sleep -Milliseconds 400
$vp2 = $box.GetCurrentPattern([System.Windows.Automation.ValuePattern]::Pattern)
"after SetFocus: kbdFocus=" + $box.Current.HasKeyboardFocus

[void][TT]::Type("ABC123")
Start-Sleep -Milliseconds 800
$after = $box.GetCurrentPattern([System.Windows.Automation.ValuePattern]::Pattern).Current.Value
"after typing: value=[" + $after + "] changed=" + ($after -ne $before)

# try direct SetValue too
try { $box.GetCurrentPattern([System.Windows.Automation.ValuePattern]::Pattern).SetValue($before) ; "SetValue(restore) OK" } catch { "SetValue failed: " + $_.Exception.Message }