# Read-only: which Edit would the new UIA logic pick in the DSH window?
$ErrorActionPreference = "Continue"
Add-Type -AssemblyName UIAutomationClient
Add-Type -AssemblyName UIAutomationTypes
$root = [System.Windows.Automation.AutomationElement]::RootElement
$all = $root.FindAll([System.Windows.Automation.TreeScope]::Children, [System.Windows.Automation.Condition]::TrueCondition)
$win = $null
for ($i = 0; $i -lt $all.Count; $i++) { $w = $all[$i]; if ($w.Current.ProcessId -eq 572) { $win = $w; break } }
if (-not $win) { "DSH window not found"; exit 1 }
$edits = $win.FindAll([System.Windows.Automation.TreeScope]::Descendants, (New-Object System.Windows.Automation.PropertyCondition([System.Windows.Automation.AutomationElement]::ControlTypeProperty, [System.Windows.Automation.ControlType]::Edit)))
"edits=" + $edits.Count
$lastWritable = $null
foreach ($e in $edits) {
  $vp = $null
  $ok = $e.TryGetCurrentPattern([System.Windows.Automation.ValuePattern]::Pattern, [ref]$vp)
  $ro = $true
  if ($ok) { $ro = $vp.Current.IsReadOnly }
  "  cls=" + $e.Current.ClassName + " name=[" + $e.Current.Name + "] writable=" + ($ok -and -not $ro)
  if ($ok -and -not $ro) { $lastWritable = $e }
}
"picked (last writable) = [" + $(if ($lastWritable) { $lastWritable.Current.Name } else { "none" }) + "]"