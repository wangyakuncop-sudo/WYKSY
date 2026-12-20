# 让新装的输入法 DLL 立刻生效。
#
# 背景：TSF 输入法 DLL 是被**每个应用进程各自加载**的。装完新 DLL 后，
# 已经打开的进程仍然挂着旧的那份，不会自动重载 —— 于是「装了 v33
# 却还是 v26 的行为」这种事会反复发生（实测 WorkBuddy 挂着 v26、
# edge 挂 v30、explorer 挂 v24，一台机器上同时跑七个不同版本）。
#
# 这个脚本做两件事：
#   1. 列出哪些进程正加载 mo_ime*.dll（让你知道重启哪些应用）
#   2. 重启 ctfmon / TextInputHost（输入法框架宿主，它们缓存 TIP 注册信息）
#
# 注意：脚本不强制杀用户的文档进程 —— 杀掉 WorkBuddy/浏览器会丢未保存内容。
# 只列出清单，由用户自己决定什么时候关。
#
# 用法（需要管理员）：
#   powershell -NoProfile -ExecutionPolicy Bypass -File reload_ime.ps1
#   powershell ... -File reload_ime.ps1 -RestartHosts     # 顺便重启宿主
param(
    [switch]$RestartHosts
)

$ErrorActionPreference = 'Continue'

Write-Host ''
Write-Host '=== 正在加载 mo_ime*.dll 的进程 ===' -ForegroundColor Cyan

$found = @()
try {
    Get-Process | ForEach-Object {
        $proc = $_
        try {
            $proc.Modules | Where-Object { $_.ModuleName -like 'mo_ime*' } | ForEach-Object {
                $script:found += [pscustomobject]@{
                    Process = $proc.ProcessName
                    Pid     = $proc.Id
                    Dll     = $_.FileName
                }
            }
        } catch {
            # 受保护进程（系统进程、其他用户的）读不到 Modules 就跳过
        }
    }
} catch {
    Write-Host "  枚举进程失败：$($_.Exception.Message)" -ForegroundColor Yellow
}

if ($found.Count -eq 0) {
    Write-Host '  (没有进程加载，说明输入法当前未激活)' -ForegroundColor Gray
} else {
    $found | Sort-Object Dll | Format-Table -AutoSize | Out-String | Write-Host

    # 最新版本以 build 目录里编号最大的 mo_ime_vNN.dll 为准。
    # 不要像旧版那样硬编码 v33：构建到 v5 后，所有进程都会被误报成旧版本。
    $latestFile = $null
    $buildDir = Join-Path $PSScriptRoot 'build'
    if (Test-Path -LiteralPath $buildDir) {
        $latest = Get-ChildItem -LiteralPath $buildDir -Filter 'mo_ime_v*.dll' -File |
            Where-Object { $_.BaseName -match '^mo_ime_v(\d+)$' } |
            Sort-Object { [int]($_.BaseName -replace '^mo_ime_v','') } -Descending |
            Select-Object -First 1
        if ($latest) { $latestFile = $latest.Name }
    }
    if ($latestFile) {
        $old = @($found | Where-Object { [IO.Path]::GetFileName($_.Dll) -ne $latestFile }).Count
        if ($old -gt 0) {
            Write-Host "  其中 $old 个进程挂的不是最新版本 $latestFile —— 这些应用必须重启才会用上新 DLL。" -ForegroundColor Yellow
        } else {
            Write-Host "  全部进程已加载最新版本 $latestFile。" -ForegroundColor Green
        }
    } else {
        Write-Host '  没找到 build\mo_ime_v*.dll，无法判断新旧；重启相关应用即可。' -ForegroundColor Yellow
    }
}

if ($RestartHosts) {
    Write-Host ''
    Write-Host '=== 重启输入法宿主 ===' -ForegroundColor Cyan
    foreach ($name in @('ctfmon', 'TextInputHost')) {
        $p = Get-Process -Name $name -ErrorAction SilentlyContinue
        if ($p) {
            try {
                $p | Stop-Process -Force -ErrorAction Stop
                Write-Host "  $name 已停止" -ForegroundColor Gray
            } catch {
                Write-Host "  $name 停止失败（多半是权限不够）：$($_.Exception.Message)" -ForegroundColor Yellow
            }
        } else {
            Write-Host "  $name 本来就没在跑" -ForegroundColor Gray
        }
    }
    # ctfmon 会由系统自动拉起；TextInputHost 由输入法框架按需拉起。
    Start-Sleep -Milliseconds 400
    if (-not (Get-Process -Name ctfmon -ErrorAction SilentlyContinue)) {
        try {
            Start-Process 'ctfmon.exe' -ErrorAction Stop
            Write-Host '  已重新拉起 ctfmon' -ForegroundColor Gray
        } catch {
            Write-Host "  ctfmon 重启失败：$($_.Exception.Message)" -ForegroundColor Yellow
        }
    }
}

Write-Host ''
Write-Host '下一步：重启上面列出的应用，然后重新打字验证。' -ForegroundColor Cyan
Write-Host ''