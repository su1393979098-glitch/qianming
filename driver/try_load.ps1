# try_load.ps1 —— 一次性加载测试（不改 bcdedit、不装东西、跑完自动清理）
#
#   # 管理员 PowerShell
#   powershell -ExecutionPolicy Bypass -File .\try_load.ps1 -Sys D:\Downloads\1.sys
#
# 它做什么：
#   1) 检查是不是管理员
#   2) 把 .sys 复制到临时目录（用随机服务名，避免和已有服务撞）
#   3) sc create → sc start → sc query
#   4) 抓系统日志（7000/7045/3023/3004 等）
#   5) 停服务 → 删服务 → 删临时文件
#   6) 按错误码给结论
#
# 它不做什么：不改 boot 配置、不装驱动到 System32、不常驻。

param(
    [Parameter(Mandatory = $true)][string]$Sys,
    [string]$ServiceName = "",
    [switch]$Keep
)

$ErrorActionPreference = 'Continue'
function Say($msg, $color = 'Gray') { Write-Host $msg -ForegroundColor $color }

# ---------- 管理员检查 ----------
$isAdmin = ([Security.Principal.WindowsPrincipal] [Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole(
    [Security.Principal.WindowsBuiltInRole]::Administrator)
Say "==========================================================" Cyan
Say " 驱动加载测试" Cyan
Say "==========================================================" Cyan
if (-not $isAdmin) {
    Say "[!] 需要管理员权限。右键 PowerShell → 以管理员身份运行，再执行本脚本。" Red
    exit 1
}

if (-not (Test-Path $Sys)) { Say "[!] 文件不存在: $Sys" Red; exit 1 }
$Sys = (Resolve-Path $Sys).Path
$hash = (Get-FileHash $Sys -Algorithm SHA256).Hash

if (-not $ServiceName) { $ServiceName = 'SigTest' + (Get-Random -Minimum 1000 -Maximum 9999) }

$tmpDir = Join-Path $env:TEMP ('sigtest_' + [guid]::NewGuid().ToString('N').Substring(0, 8))
New-Item -ItemType Directory -Force -Path $tmpDir | Out-Null
$tmpSys = Join-Path $tmpDir 'test.sys'
Copy-Item $Sys $tmpSys -Force

Say ""
Say "文件      : $Sys"
Say "SHA256    : $hash"
Say "临时副本  : $tmpSys"
Say "服务名    : $ServiceName"
Say ""

$t0 = Get-Date

# ---------- 创建服务 ----------
Say "--- [1/5] sc create ---" Cyan
$out = & sc.exe create $ServiceName type= kernel binPath= $tmpSys start= demand 2>&1 | Out-String
Say $out.TrimEnd()
if ($LASTEXITCODE -ne 0 -and $out -notmatch '已存在|already exists|1073') {
    Say "[!] 创建服务失败（exit=$LASTEXITCODE）" Red
}

# ---------- 启动 ----------
Say "--- [2/5] sc start ---" Cyan
$out = & sc.exe start $ServiceName 2>&1 | Out-String
Say $out.TrimEnd()
$startErr = 0
if ($out -match '(?:FAILED|失败)\s+(\d+)') { $startErr = [int]$Matches[1] }
elseif ($out -match '(?:FAILED|失败)[^\d]*(\d{2,5})') { $startErr = [int]$Matches[1] }
Say "解析到的错误码: $startErr"

Start-Sleep -Milliseconds 800

# ---------- 查询 ----------
Say "--- [3/5] sc query ---" Cyan
$q = & sc.exe query $ServiceName 2>&1 | Out-String
Say $q.TrimEnd()
$running = ($q -match 'RUNNING')

# ---------- 驱动是否真的在内存里 ----------
Say "--- [4/5] 驱动列表 ---" Cyan
$drv = Get-CimInstance Win32_SystemDriver -ErrorAction SilentlyContinue |
       Where-Object { $_.Name -eq $ServiceName }
if ($drv) { $drv | Select-Object Name, State, Started, PathName | Format-List | Out-String | Write-Host }
else { Say " (Win32_SystemDriver 里没看到它)" }

# ---------- 日志 ----------
Say "--- [5/5] 事件日志（最近 5 分钟）---" Cyan
$since = $t0.AddMinutes(-1)
try {
    Get-WinEvent -FilterHashtable @{ LogName = 'System'; StartTime = $since } -ErrorAction Stop |
        Where-Object { $_.Id -in 7000, 7001, 7023, 7026, 7034, 7045, 7040 } |
        Select-Object TimeCreated, Id, @{n = 'Msg'; e = { ($_.Message -replace "`r?`n", ' ') }} |
        Format-List | Out-String | Write-Host
} catch { Say " 读系统日志失败: $($_.Exception.Message)" }

try {
    Get-WinEvent -LogName 'Microsoft-Windows-CodeIntegrity/Operational' -MaxEvents 30 -ErrorAction Stop |
        Where-Object { $_.TimeCreated -ge $since -and $_.Id -in 3023, 3033, 3004, 3082, 3089 } |
        Select-Object TimeCreated, Id, @{n = 'Msg'; e = { ($_.Message -replace "`r?`n", ' ') }} |
        Format-List | Out-String | Write-Host
} catch { Say " 读代码完整性日志失败: $($_.Exception.Message)" }

# ---------- 清理 ----------
Say "--- 清理 ---" Cyan
if ($running) { & sc.exe stop $ServiceName | Out-Null }
Start-Sleep -Milliseconds 500
& sc.exe delete $ServiceName | Out-Null
if (-not $Keep) { Remove-Item $tmpDir -Recurse -Force -ErrorAction SilentlyContinue }
Say " 服务已删除$(if (-not $Keep) { '，临时文件已清理' })"

# ---------- 结论 ----------
Say ""
Say "==========================================================" Cyan
Say " 结论" Cyan
Say "==========================================================" Cyan
if ($running) {
    Say " [通过] 驱动成功加载（STATE: RUNNING）" Green
    Say " 说明这台机器接受这张签名（安全启动关闭 + 老交叉签名路径生效）"
    Say " 下一步：进 BE 对局，在局内再加载一次，观察有没有被踢/崩溃"
}
else {
    switch ($startErr) {
        577  { Say " [失败] 577 = ERROR_INVALID_IMAGE_HASH"            Red; Say "  含义：签名无效。这张证书 2015 年就过期，时间戳却是 2026 年，时间上不成立。" }
        1275 { Say " [失败] 1275 = ERROR_DRIVER_BLOCKED"                Red; Say "  含义：被驱动阻止列表拦下（微软易受攻击驱动名单 / HVCI / 策略）。" }
        1058 { Say " [失败] 1058 = 服务被禁用"                          Red; Say "  含义：本机策略不允许该服务启动，换个服务名或检查组策略。" }
        1053 { Say " [失败] 1053 = 服务没有响应启动请求"                Red; Say "  含义：驱动 DriverEntry 里出错了（或超时）。" }
        2    { Say " [失败] 2 = 文件找不到"                             Red }
        5    { Say " [失败] 5 = 拒绝访问"                               Red }
        default {
            Say " [失败] 错误码 $startErr" Red
            Say "  看上面系统日志里 7000 的那条（它会写真实原因）"
        }
    }
    Say ""
    Say " 常见对应关系：577=签名无效 / 1275=被阻止 / 3023 事件=证书已吊销"
}
Say ""
