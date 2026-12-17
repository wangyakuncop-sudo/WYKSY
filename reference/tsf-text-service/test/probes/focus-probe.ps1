# Read-only probe: which editable element actually has keyboard focus?
$ErrorActionPreference = "Continue"
Add-Type -AssemblyName UIAutomationClient
Add-Type -AssemblyName UIAutomationTypes

$root = [System.Windows.Automation.AutomationElement]::RootElement
$all = $root.FindAll([System.Windows.Automation.TreeScope]::Children, [System.Windows.Automation.Condition]::TrueCondition)

$f = [System.Windows.Automation.AutomationElement]::FocusedElement
if ($f) {
  "global focus: type=" + $f.Current.ControlType.ProgrammaticName + " cls=" + $f.Current.ClassName + " hasKbdFocus=" + $f.Current.HasKeyboardFocus + " isFocusable=" + $f.Current.IsKeyboardFocusable
} else { "global focus: none" }

foreach ($w in $all) {
  if ($w.Current.ProcessId -ne 2444) { continue }
  if ($w.Current.ClassName -ne "Chrome_WidgetWin_1") { continue }
  "--- window: " + $w.Current.Name
  $edits = $w.FindAll([System.Windows.Automation.TreeScope]::Descendants, (New-Object System.Windows.Automation.PropertyCondition([System.Windows.Automation.AutomationElement]::ControlTypeProperty, [System.Windows.Automation.ControlType]::Edit)))
  "    edits=" + $edits.Count
  foreach ($e in $edits) {
    $vp = $null
    $ok = $e.TryGetCurrentPattern([System.Windows.Automation.ValuePattern]::Pattern, [ref]$vp)
    $ro = ""
    if ($ok) { $ro = " readonly=" + $vp.Current.IsReadOnly }
    "      cls=" + $e.Current.ClassName + " name=[" + $e.Current.Name + "] hasKbdFocus=" + $e.Current.HasKeyboardFocus + " kbdFocusable=" + $e.Current.IsKeyboardFocusable + " vp=" + $ok + $ro
  }
}