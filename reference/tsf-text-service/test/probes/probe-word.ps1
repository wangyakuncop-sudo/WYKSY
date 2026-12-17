# Probe the Word window UIA structure (read-only).
$ErrorActionPreference = "Continue"
Add-Type -AssemblyName UIAutomationClient
Add-Type -AssemblyName UIAutomationTypes

$root = [System.Windows.Automation.AutomationElement]::RootElement
$all = $root.FindAll([System.Windows.Automation.TreeScope]::Children, [System.Windows.Automation.Condition]::TrueCondition)
$win = $null
for ($i = 0; $i -lt $all.Count; $i++) { if ($all[$i].Current.ProcessId -eq 10308) { $win = $all[$i]; break } }
if (-not $win) { "Word window not found"; exit 1 }
"window: " + $win.Current.Name + "  class=" + $win.Current.ClassName

$cond = New-Object System.Windows.Automation.OrCondition(
    (New-Object System.Windows.Automation.PropertyCondition([System.Windows.Automation.AutomationElement]::ControlTypeProperty, [System.Windows.Automation.ControlType]::Edit)),
    (New-Object System.Windows.Automation.PropertyCondition([System.Windows.Automation.AutomationElement]::ControlTypeProperty, [System.Windows.Automation.ControlType]::Document)),
    (New-Object System.Windows.Automation.PropertyCondition([System.Windows.Automation.AutomationElement]::ControlTypeProperty, [System.Windows.Automation.ControlType]::ComboBox)),
    (New-Object System.Windows.Automation.PropertyCondition([System.Windows.Automation.AutomationElement]::ControlTypeProperty, [System.Windows.Automation.ControlType]::Pane)))

$cands = $win.FindAll([System.Windows.Automation.TreeScope]::Descendants, $cond)
"candidates=" + $cands.Count
$n = 0
foreach ($e in $cands) {
    $n++
    if ($n -gt 18) { "  ..."; break }
    $vp = $null
    $hasVp = $e.TryGetCurrentPattern([System.Windows.Automation.ValuePattern]::Pattern, [ref]$vp)
    $tp = $null
    $hasTp = $e.TryGetCurrentPattern([System.Windows.Automation.TextPattern]::Pattern, [ref]$tp)
    $ro = ""
    if ($hasVp) { $ro = " ro=" + $vp.Current.IsReadOnly }
    "  cls=" + $e.Current.ClassName + " name=[" + $e.Current.Name + "] type=" + $e.Current.ControlType.ProgrammaticName + " vp=" + $hasVp + $ro + " tp=" + $hasTp + " kbdFocus=" + $e.Current.HasKeyboardFocus
}

"--- global focus ---"
$f = [System.Windows.Automation.AutomationElement]::FocusedElement
if ($f) { "focus: " + $f.Current.ControlType.ProgrammaticName + " cls=" + $f.Current.ClassName + " name=[" + $f.Current.Name + "]" } else { "none" }