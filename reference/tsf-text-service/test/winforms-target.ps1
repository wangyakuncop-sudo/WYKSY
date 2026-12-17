# Disposable WinForms text target for TSF write tests (ASCII only).
Add-Type -AssemblyName System.Windows.Forms
Add-Type -AssemblyName System.Drawing

$form = New-Object System.Windows.Forms.Form
$form.Text = 'WI TSF Test Target'
$form.Width = 640
$form.Height = 320
$form.StartPosition = 'CenterScreen'

$box = New-Object System.Windows.Forms.TextBox
$box.Multiline = $true
$box.Dock = 'Fill'
$form.Controls.Add($box)

$form.Add_Shown({ $form.Activate(); $box.Focus() })

$probe = New-Object System.Windows.Forms.Timer
$probe.Interval = 400
$probe.Add_Tick({
    $len = $box.Text.Length
    $first = if ($len -gt 0) { $box.Text.Substring(0, [Math]::Min(12, $len)) } else { '' }
    Set-Content -Path (Join-Path $env:TEMP 'wi-tsf-target-len.txt') -Value ("len=$len first12=$first") -Encoding ASCII
})
$probe.Start()

$life = New-Object System.Windows.Forms.Timer
$life.Interval = 120000
$life.Add_Tick({ $form.Close() })
$life.Start()

[void]$form.Show()
[System.Windows.Forms.Application]::Run($form)
