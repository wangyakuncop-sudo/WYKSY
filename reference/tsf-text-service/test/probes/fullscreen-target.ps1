# Borderless fullscreen text target: used to verify the fullscreen guard
# (SpeechSkipFullscreen) skips the TSF write instead of switching IME on top of a game.
Add-Type -AssemblyName System.Windows.Forms
Add-Type -AssemblyName System.Drawing

$form = New-Object System.Windows.Forms.Form
$form.Text = 'WI Fullscreen Target'
$form.FormBorderStyle = 'None'
$form.StartPosition = 'Manual'
$form.Bounds = [System.Windows.Forms.Screen]::PrimaryScreen.Bounds
$form.TopMost = $false

$box = New-Object System.Windows.Forms.TextBox
$box.Multiline = $true
$box.Dock = 'Fill'
$form.Controls.Add($box)
$form.Add_Shown({ $form.Activate(); $box.Focus() })

$probe = New-Object System.Windows.Forms.Timer
$probe.Interval = 400
$probe.Add_Tick({
    $len = $box.Text.Length
    Set-Content -Path (Join-Path $env:TEMP 'wi-tsf-fs-len.txt') -Value ("len=$len") -Encoding ASCII
})
$probe.Start()

$life = New-Object System.Windows.Forms.Timer
$life.Interval = 60000
$life.Add_Tick({ $form.Close() })
$life.Start()

[void]$form.Show()
[System.Windows.Forms.Application]::Run($form)
