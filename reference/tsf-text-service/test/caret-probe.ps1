# WinForms probe: shows caret position so we can verify short-press replay.
Add-Type -AssemblyName System.Windows.Forms
Add-Type -AssemblyName System.Drawing

$form = New-Object System.Windows.Forms.Form
$form.Text = 'WI Caret Probe'
$form.Width = 560
$form.Height = 220
$form.StartPosition = 'CenterScreen'

$box = New-Object System.Windows.Forms.TextBox
$box.Multiline = $true
$box.Dock = 'Fill'
$box.Font = New-Object System.Drawing.Font('Consolas', 14)
$box.Text = 'ABCDEFGHIJ'
$form.Controls.Add($box)

$form.Add_Shown({ $form.Activate(); $box.Focus(); $box.SelectionLength = 0; $box.SelectionStart = 3 })

$probe = New-Object System.Windows.Forms.Timer
$probe.Interval = 150
$probe.Add_Tick({
    Set-Content -Path (Join-Path $env:TEMP 'wi-caret.txt') -Value ("start=" + $box.SelectionStart + " len=" + $box.SelectionLength) -Encoding ASCII
})
$probe.Start()

$life = New-Object System.Windows.Forms.Timer
$life.Interval = 90000
$life.Add_Tick({ $form.Close() })
$life.Start()

[void]$form.Show()
[System.Windows.Forms.Application]::Run($form)
