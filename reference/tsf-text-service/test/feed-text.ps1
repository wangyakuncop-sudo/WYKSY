# S1 harness: host the pipe server, accept only the connection from the expected PID
# (or from the process owning the foreground window), send one line, print the reply.
param(
    [string]$Text = 'S1 probe: hello from WI.Speech.Tsf',
    [string]$PipeName = 'WI.Speech.Tsf.v2',
    [int]$ExpectedPid = 0,
    [int]$TimeoutMs = 90000,
    [switch]$AcceptAnyProcess
)

$ErrorActionPreference = 'Continue'

Add-Type @'
using System;
using System.Runtime.InteropServices;

public static class Fg2 {
    [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
    public static uint ForegroundPid() {
        uint p = 0;
        IntPtr h = GetForegroundWindow();
        if (h != IntPtr.Zero) GetWindowThreadProcessId(h, out p);
        return p;
    }
}
'@

$deadline = (Get-Date).AddMilliseconds($TimeoutMs)
$utf8 = New-Object System.Text.UTF8Encoding($false)

while ((Get-Date) -lt $deadline) {
    $fgPid = [Fg2]::ForegroundPid()
    $srv = New-Object System.IO.Pipes.NamedPipeServerStream(
        $PipeName, [System.IO.Pipes.PipeDirection]::InOut, 1,
        [System.IO.Pipes.PipeTransmissionMode]::Byte, [System.IO.Pipes.PipeOptions]::None)

    $remaining = [int][Math]::Max(1000, ($deadline - (Get-Date)).TotalMilliseconds)
    $wait = $srv.WaitForConnectionAsync()
    if (-not $wait.Wait($remaining)) {
        Write-Host '[feed] TIMEOUT - no TIP connected'
        $srv.Dispose(); exit 1
    }

    $reader = New-Object System.IO.StreamReader($srv, $utf8)
    $writer = New-Object System.IO.StreamWriter($srv, $utf8)
    $writer.NewLine = "`n"
    $writer.AutoFlush = $true

    $hello = $null
    $readTask = $reader.ReadLineAsync()
    if ($readTask.Wait(800)) { $hello = $readTask.Result } else { $hello = '' }

    $tipPid = 0
    if ($hello -match '^HELLO (\d+)$') { $tipPid = [int]$Matches[1] }

    $wanted = if ($ExpectedPid -gt 0) { $ExpectedPid } else { $fgPid }
    if (-not $AcceptAnyProcess -and $tipPid -ne $wanted) {
        Write-Host ("[feed] ignoring pid " + $tipPid + " (wanted " + $wanted + ", hello='" + $hello + "')")
        $writer.Dispose(); $reader.Dispose(); $srv.Dispose()
        Start-Sleep -Milliseconds 150
        continue
    }

    Write-Host ("[feed] accepted pid " + $tipPid + " (wanted " + $wanted + ")")
    $writer.WriteLine($Text)
    $replyTask = $reader.ReadLineAsync()
    if ($replyTask.Wait(5000)) { Write-Host ("[feed] reply: " + $replyTask.Result) }
    else { Write-Host '[feed] no reply within 5 s' }

    $writer.Dispose(); $reader.Dispose(); $srv.Dispose()
    exit 0
}

Write-Host '[feed] TIMEOUT'
exit 1
