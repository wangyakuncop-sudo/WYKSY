# Read-only UIA inspection of the DSH window (ASCII only).
$ErrorActionPreference = "Continue"
Add-Type -AssemblyName UIAutomationClient
Add-Type -AssemblyName UIAutomationTypes

$root = [System.Windows.Automation.AutomationElement]::RootElement
$all = $root.FindAll([System.Windows.Automation.TreeScope]::Children, [System.Windows.Automation.Condition]::TrueCondition)

$target = $null
for ($i = 0; $i -lt $all.Count; $i++) {
    $w = $all[$i]
    if ($w.Current.ProcessId -eq 572 -and $w.Current.ClassName -eq "Chrome_WidgetWin_1") { $target = $w; break }
}
if (-not $target) { "DSH window not found"; exit 1 }
"window=[" + $target.Current.Name + "] pid=" + $target.Current.ProcessId

"--- focus element ---"
$f = [System.Windows.Automation.AutomationElement]::FocusedElement
if ($f) { "focus: type=" + $f.Current.ControlType.ProgrammaticName + " class=" + $f.Current.ClassName + " name=[" + $f.Current.Name + "] valuePat=" + $f.TryGetCurrentPattern([System.Windows.Automation.ValuePattern]::Pattern, [ref]$null) } else { "no focused element" }

"--- Edit / Document elements in the window ---"
$cond = New-Object System.Windows.Automation.OrCondition(
    (New-Object System.Windows.Automation.PropertyCondition([System.Windows.Automation.AutomationElement]::ControlTypeProperty, [System.Windows.Automation.ControlType]::Edit)),
    (New-Object System.Windows.Automation.PropertyCondition([System.Windows.Automation.AutomationElement]::ControlTypeProperty, [System.Windows.Automation.ControlType]::Document)))
$elems = $target.FindAll([System.Windows.Automation.TreeScope]::Descendants, $cond)
"count=" + $elems.Count
$n = 0
foreach ($e in $elems) {
    $n++
    if ($n -gt 12) { break }
    $vp = $null
    $hasVp = $e.TryGetCurrentPattern([System.Windows.Automation.ValuePattern]::Pattern, [ref]$vp)
    $ro = ""
    if ($hasVp) { $ro = "readonly=" + $vp.Current.IsReadOnly + " value=[" + $vp.Current.Value + "]" }
    "  [$n] type=" + $e.Current.ControlType.ProgrammaticName + " cls=" + $e.Current.ClassName + " id=" + $e.Current.AutomationId + " name=[" + $e.Current.Name + "] vp=" + $hasVp + " " + $ro
}