# Verify UIA SetValue works without the window being foreground.
$ErrorActionPreference = "Continue"
Add-Type -AssemblyName UIAutomationClient
Add-Type -AssemblyName UIAutomationTypes

function Get-Box {
    $root = [System.Windows.Automation.AutomationElement]::RootElement
    $all = $root.FindAll([System.Windows.Automation.TreeScope]::Children, [System.Windows.Automation.Condition]::TrueCondition)
    $win = $null
    for ($i = 0; $i -lt $all.Count; $i++) { if ($all[$i].Current.ProcessId -eq 572) { $win = $all[$i]; break } }
    if (-not $win) { return $null }
    $edits = $win.FindAll([System.Windows.Automation.TreeScope]::Descendants, (New-Object System.Windows.Automation.PropertyCondition([System.Windows.Automation.AutomationElement]::ControlTypeProperty, [System.Windows.Automation.ControlType]::Edit)))
    foreach ($e in $edits) {
        $vp = $null
        if ($e.TryGetCurrentPattern([System.Windows.Automation.ValuePattern]::Pattern, [ref]$vp)) {
            if ($e.Current.ClassName -like "*Omnibox*") { continue }
            if (-not $vp.Current.IsReadOnly) { return @{ Element = $e; Value = $vp.Current.Value; Vp = $vp } }
        }
    }
    return $null
}

Add-Type @'
using System; using System.Runtime.InteropServices;
public static class FGX {
  [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
  [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint p);
  public static int Pid() { uint p; GetWindowThreadProcessId(GetForegroundWindow(), out p); return (int)p; }
}
'@
"foreground pid=" + [FGX]::Pid() + "  (DSH 是 572)"

$box = Get-Box
if (-not $box) { "DSH input not found"; exit 1 }
$before = $box.Value
"before: length=" + $before.Length + " value=[" + $before.Replace("`n","\n") + "]"

$probe = $before + "UIA-PROBE"
$box.Vp.SetValue($probe)
Start-Sleep -Milliseconds 600

$after = Get-Box
"after:  length=" + $after.Value.Length + " containsProbe=" + ($after.Value -like "*UIA-PROBE*")

# restore
$after.Vp.SetValue($before)
Start-Sleep -Milliseconds 400
$restored = Get-Box
"restored: length=" + $restored.Value.Length + " equalBefore=" + ($restored.Value -eq $before)