# Decisive test: inject into the live DSH input box and read the value back.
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
            if (-not $vp.Current.IsReadOnly) { return @{ Element = $e; Value = $vp.Current.Value } }
        }
    }
    return $null
}

$box = Get-Box
if (-not $box) { "DSH input not found"; exit 1 }
$before = $box.Value
"before: length=" + $before.Length + " value=[" + $before + "]"

$wi = "E:\WI\tools\WI.Cli\bin\x64\Debug\net10.0-windows\wi.exe"
"--- inject ---"
& $wi speech inject "INJECT-PROBE-123" --pid 572 2>&1 | ForEach-Object { $_.ToString() }
Start-Sleep -Milliseconds 900

$after = Get-Box
$afterValue = $after.Value
"after:  length=" + $afterValue.Length + " value=[" + $afterValue + "]"
"changed: " + ($afterValue.Length -ne $before.Length)

# restore the original content so nothing is left behind
$vp2 = $after.Element.GetCurrentPattern([System.Windows.Automation.ValuePattern]::Pattern)
$vp2.SetValue($before)
Start-Sleep -Milliseconds 300
$restored = Get-Box
"restored: length=" + $restored.Value.Length