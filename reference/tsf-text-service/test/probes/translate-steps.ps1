# Step-by-step: find er8xn, check writability, try SetFocus, try SetValue.
$ErrorActionPreference = "Continue"
Add-Type -AssemblyName UIAutomationClient
Add-Type -AssemblyName UIAutomationTypes

$root = [System.Windows.Automation.AutomationElement]::RootElement
$all = $root.FindAll([System.Windows.Automation.TreeScope]::Children, [System.Windows.Automation.Condition]::TrueCondition)
$win = $null
for ($i = 0; $i -lt $all.Count; $i++) { if ($all[$i].Current.ProcessId -eq 1596) { $win = $all[$i]; break } }
if (-not $win) { "edge not found"; exit 1 }

$cond = New-Object System.Windows.Automation.OrCondition(
    (New-Object System.Windows.Automation.PropertyCondition([System.Windows.Automation.AutomationElement]::ControlTypeProperty, [System.Windows.Automation.ControlType]::Edit)),
    (New-Object System.Windows.Automation.PropertyCondition([System.Windows.Automation.AutomationElement]::ControlTypeProperty, [System.Windows.Automation.ControlType]::Document)),
    (New-Object System.Windows.Automation.PropertyCondition([System.Windows.Automation.AutomationElement]::ControlTypeProperty, [System.Windows.Automation.ControlType]::ComboBox)))

$cands = $win.FindAll([System.Windows.Automation.TreeScope]::Descendants, $cond)
"candidates=" + $cands.Count
$box = $null
foreach ($e in $cands) {
    $vp = $null
    $has = $e.TryGetCurrentPattern([System.Windows.Automation.ValuePattern]::Pattern, [ref]$vp)
    $ro = ""
    if ($has) { $ro = " ro=" + $vp.Current.IsReadOnly }
    "  type=" + $e.Current.ControlType.ProgrammaticName + " cls=" + $e.Current.ClassName + " name=[" + $e.Current.Name + "] vp=" + $has + $ro + " kbdFocus=" + $e.Current.HasKeyboardFocus
    if ($has -and -not $vp.Current.IsReadOnly -and $e.Current.ClassName -notlike "*Omnibox*") { $box = $e }
}

if (-not $box) { "no writable box"; exit 1 }
"picked: cls=" + $box.Current.ClassName + " name=[" + $box.Current.Name + "]"

"--- SetFocus ---"
try { $box.SetFocus(); "SetFocus OK; kbdFocus=" + $box.Current.HasKeyboardFocus } catch { "SetFocus failed: " + $_.Exception.Message }
Start-Sleep -Milliseconds 400
"kbdFocus after: " + $box.Current.HasKeyboardFocus

"--- SetValue ---"
try {
    $vp2 = $box.GetCurrentPattern([System.Windows.Automation.ValuePattern]::Pattern)
    $vp2.SetValue("PROBE-XYZ")
    Start-Sleep -Milliseconds 400
    $now = $box.GetCurrentPattern([System.Windows.Automation.ValuePattern]::Pattern).Current.Value
    "SetValue OK, value now=[" + $now + "]"
    $vp2.SetValue("")
} catch { "SetValue failed: " + $_.Exception.Message }