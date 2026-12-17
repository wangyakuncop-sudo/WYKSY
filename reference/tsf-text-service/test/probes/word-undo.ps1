# Focus the Word body via UIA, then send Ctrl+Z to remove the probe text.
$ErrorActionPreference = "Continue"
Add-Type -AssemblyName UIAutomationClient
Add-Type -AssemblyName UIAutomationTypes
Add-Type @'
using System; using System.Runtime.InteropServices;
public static class UZ2
{
    [StructLayout(LayoutKind.Sequential)] public struct KEYBDINPUT { public ushort wVk; public ushort wScan; public uint dwFlags; public uint time; public IntPtr dwExtraInfo; }
    [StructLayout(LayoutKind.Explicit, Size=40)] public struct INPUT { [FieldOffset(0)] public uint type; [FieldOffset(8)] public KEYBDINPUT ki; }
    [DllImport("user32.dll")] public static extern uint SendInput(uint n, INPUT[] i, int size);
    [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
    public static void CtrlZ(int times) {
        for (var k = 0; k < times; k++) {
            var a = new INPUT[4];
            a[0].type=1; a[0].ki.wVk=0x11; a[0].ki.dwFlags=0;
            a[1].type=1; a[1].ki.wVk=0x5A; a[1].ki.dwFlags=0;
            a[2].type=1; a[2].ki.wVk=0x5A; a[2].ki.dwFlags=0x2;
            a[3].type=1; a[3].ki.wVk=0x11; a[3].ki.dwFlags=0x2;
            SendInput(4, a, 40);
            System.Threading.Thread.Sleep(300);
        }
    }
}
'@

$root = [System.Windows.Automation.AutomationElement]::RootElement
$all = $root.FindAll([System.Windows.Automation.TreeScope]::Children, [System.Windows.Automation.Condition]::TrueCondition)
$win = $null
for ($i=0; $i -lt $all.Count; $i++) { if ($all[$i].Current.ProcessId -eq 10308) { $win = $all[$i]; break } }
if (-not $win) { "Word not running"; exit 1 }

$c = New-Object System.Windows.Automation.AndCondition(
    (New-Object System.Windows.Automation.PropertyCondition([System.Windows.Automation.AutomationElement]::ControlTypeProperty, [System.Windows.Automation.ControlType]::Document)),
    (New-Object System.Windows.Automation.PropertyCondition([System.Windows.Automation.AutomationElement]::ClassNameProperty, "_WwG")))
$body = $win.FindFirst([System.Windows.Automation.TreeScope]::Descendants, $c)
if (-not $body) { "body not found"; exit 1 }

[void][UZ2]::SetForegroundWindow([IntPtr]$win.Current.NativeWindowHandle)
Start-Sleep -Milliseconds 400
$body.SetFocus()
Start-Sleep -Milliseconds 400

$tp = $body.GetCurrentPattern([System.Windows.Automation.TextPattern]::Pattern)
"before: len=" + $tp.DocumentRange.GetText(200).Length

[UZ2]::CtrlZ(3)
Start-Sleep -Milliseconds 600

$after = $body.GetCurrentPattern([System.Windows.Automation.TextPattern]::Pattern).DocumentRange.GetText(200)
"after:  len=" + $after.Length + " content=[" + $after.Replace("`r","").Replace("`n","") + "]"