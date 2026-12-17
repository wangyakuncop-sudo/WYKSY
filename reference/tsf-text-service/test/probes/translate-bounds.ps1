# Where are the editable-ish elements on the Google Translate page? (read-only)
$ErrorActionPreference = "Continue"
Add-Type -AssemblyName UIAutomationClient
Add-Type -AssemblyName UIAutomationTypes

$root = [System.Windows.Automation.AutomationElement]::RootElement
$all = $root.FindAll([System.Windows.Automation.TreeScope]::Children, [System.Windows.Automation.Condition]::TrueCondition)
$win = $null
for ($i = 0; $i -lt $all.Count; $i++) { if ($all[$i].Current.ProcessId -eq 1596) { $win = $all[$i]; break } }
if (-not $win) { "edge not found"; exit 1 }
$wr = $win.Current.BoundingRectangle
"window rect: " + $wr

$cond = New-Object System.Windows.Automation.OrCondition(
    (New-Object System.Windows.Automation.PropertyCondition([System.Windows.Automation.AutomationElement]::ControlTypeProperty, [System.Windows.Automation.ControlType]::Edit)),
    (New-Object System.Windows.Automation.PropertyCondition([System.Windows.Automation.AutomationElement]::ControlTypeProperty, [System.Windows.Automation.ControlType]::Document)))
$elems = $win.FindAll([System.Windows.Automation.TreeScope]::Descendants, $cond)
"--- Edit/Document with bounds ---"
foreach ($e in $elems) {
    $r = $e.Current.BoundingRectangle
    $vp = $null
    $hasVp = $e.TryGetCurrentPattern([System.Windows.Automation.ValuePattern]::Pattern, [ref]$vp)
    $ro = ""
    if ($hasVp) { $ro = " ro=" + $vp.Current.IsReadOnly }
    "type=" + $e.Current.ControlType.ProgrammaticName + " cls=" + $e.Current.ClassName + " name=[" + $e.Current.Name + "] rect=" + [int]$r.X + "," + [int]$r.Y + " " + [int]$r.Width + "x" + [int]$r.Height + " vp=" + $hasVp + $ro
}

"--- any element with keyboard focus in page ---"
$f = [System.Windows.Automation.AutomationElement]::FocusedElement
if ($f) { "global focus: " + $f.Current.ControlType.ProgrammaticName + " cls=" + $f.Current.ClassName + " name=[" + $f.Current.Name + "]" }