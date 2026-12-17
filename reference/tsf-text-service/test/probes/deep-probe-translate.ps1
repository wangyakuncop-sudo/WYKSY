# Deep UIA probe of the Google Translate page (read-only).
$ErrorActionPreference = "Continue"
Add-Type -AssemblyName UIAutomationClient
Add-Type -AssemblyName UIAutomationTypes

$root = [System.Windows.Automation.AutomationElement]::RootElement
$all = $root.FindAll([System.Windows.Automation.TreeScope]::Children, [System.Windows.Automation.Condition]::TrueCondition)
$win = $null
for ($i = 0; $i -lt $all.Count; $i++) { if ($all[$i].Current.ProcessId -eq 1596) { $win = $all[$i]; break } }
if (-not $win) { "edge window not found"; exit 1 }
"window: " + $win.Current.Name

$types = @("Edit", "Document", "Text", "Group", "Pane")
foreach ($t in $types) {
    $ct = [System.Windows.Automation.ControlType]::$t
    $cond = New-Object System.Windows.Automation.PropertyCondition([System.Windows.Automation.AutomationElement]::ControlTypeProperty, $ct)
    $found = $win.FindAll([System.Windows.Automation.TreeScope]::Descendants, $cond)
    "--- $t : " + $found.Count
    $n = 0
    foreach ($e in $found) {
        $n++
        if ($n -gt 8) { "    ..."; break }
        $vp = $null
        $hasVp = $e.TryGetCurrentPattern([System.Windows.Automation.ValuePattern]::Pattern, [ref]$vp)
        $tp = $null
        $hasTp = $e.TryGetCurrentPattern([System.Windows.Automation.TextPattern]::Pattern, [ref]$tp)
        $ro = ""
        if ($hasVp) { $ro = " ro=" + $vp.Current.IsReadOnly }
        "    cls=" + $e.Current.ClassName + " name=[" + $e.Current.Name + "] kbdFocus=" + $e.Current.HasKeyboardFocus + " focusable=" + $e.Current.IsKeyboardFocusable + " vp=" + $hasVp + $ro + " tp=" + $hasTp
    }
}