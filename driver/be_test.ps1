# be_test.ps1 —— BE 在线加载测试（观察窗口 + 自动清理）
#
#   # 管理员 PowerShell，游戏已经启动（大厅或对局里都行）
#   powershell -ExecutionPolicy Bypass -File .\be_test.ps1 -Sys D:\Downloads\1.sys -Seconds 300
#
# 它做什么：
#   1) 确认 BE 真在场（BEDaisy 驱动 / BEService / cuisine_royale 进程）
#   2) 加载你的 .sys（随机服务名，副本放 %TEMP%）
#   3) 每 15 秒打印一次：游戏进程还在吗？BEDaisy 还在吗？服务还是 RUNNING 吗？窗口标题变了吗？
#   4) 结束时停服务、删服务、删临时文件
#   5) 把这段时间的系统日志（7000/7045/3023）打出来
#
# 它不做什么：不改 bcdedit、不装进 System32、不留常驻。

param(
    [Parameter(Mandatory = $true)][string]$Sys,
    [int]$Seconds = 300,
    [string]$ServiceName = "",
    [int]$IntervalSec = 15
)

$ErrorActionPreference = 'Continue'
function Say($m, $c = 'Gray') { Write-Host $m -ForegroundColor $c }

$isAdmin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole(
    [Security.Principal.WindowsBuiltInRole]::Administrator)
Say "==========================================================" Cyan
Say " BE 在线驱动加载测试" Cyan
Say "==========================================================" Cyan
if (-not $isAdmin) { Say "[!] 需要管理员权限" Red; exit 1 }
if (-not (Test-Path $Sys)) { Say "[!] 文件不存在: $Sys" Red; exit 1 }

# ---------- BE 是否在场 ----------
Say ""
Say "--- 环境检查 ---" Cyan
$beDrv  = Get-CimInstance Win32_SystemDriver -ErrorAction SilentlyContinue | Where-Object { $_.Name -eq 'BEDaisy' }
$beSvc  = Get-Service -Name 'BEService' -ErrorAction SilentlyContinue
$game   = Get-Process -Name 'cuisine_royale' -ErrorAction SilentlyContinue | Select-Object -First 1
$game2  = Get-Process -Name 'cuisine_royale_BE' -ErrorAction SilentlyContinue | Select-Object -First 1

$beOn = $false
if ($beDrv) { Say (" BEDaisy 驱动 : {0}" -f $beDrv.State) ; if ($beDrv.State -eq 'Running') { $beOn = $true } }
else        { Say " BEDaisy 驱动 : 未加载" Yellow }

if ($beSvc) { Say (" BEService    : {0}" -f $beSvc.Status) } else { Say " BEService    : 未安装/未运行" Yellow }

if ($game)  { Say (" 游戏进程     : cuisine_royale.exe  PID {0}" -f $game.Id) ; $beOn = $true }
elseif ($game2) { Say (" 游戏进程     : cuisine_royale_BE.exe  PID {0}" -f $game2.Id) }
else        { Say " 游戏进程     : 没找到（先启动游戏再跑这个脚本）" Yellow }

if (-not $beOn) {
    Say ""; Say "[!] BE 看起来不在场，这个测试就失去意义了。" Red
    Say "    请从 Steam 正常启动游戏（走 BE 启动器），再重新运行本脚本。"
    exit 1
}

$hash = (Get-FileHash $Sys -Algorithm SHA256).Hash
if (-not $ServiceName) { $ServiceName = 'BeSigTest' + (Get-Random -Minimum 1000 -Maximum 9999) }
$tmpDir = Join-Path $env:TEMP ('besig_' + [guid]::NewGuid().ToString('N').Substring(0, 8))
New-Item -ItemType Directory -Force -Path $tmpDir | Out-Null
$tmpSys = Join-Path $tmpDir 'test.sys'
Copy-Item $Sys $tmpSys -Force

Say ""
Say " 文件     : $Sys"
Say " SHA256   : $hash"
Say " 服务名   : $ServiceName"
Say " 观察时长 : $Seconds 秒"
Say ""

$t0 = Get-Date

# ---------- 加载 ----------
Say "--- 加载驱动（这就是「被检测」的那一刻）---" Cyan
$out = & sc.exe create $ServiceName type= kernel binPath= $tmpSys start= demand 2>&1 | Out-String
Say $out.TrimEnd()
$out = & sc.exe start $ServiceName 2>&1 | Out-String
Say $out.TrimEnd()
$loadErr = 0
if ($out -match '(?:FAILED|失败)\s+(\d+)') { $loadErr = [int]$Matches[1] }
Start-Sleep -Milliseconds 800

$q = & sc.exe query $ServiceName 2>&1 | Out-String
$running = ($q -match 'RUNNING')
Say (" 状态: {0}" -f ($(if ($running) { 'RUNNING（已加载）' } else { "未运行，错误码 $loadErr" })))

if (-not $running) {
    Say " 加载就失败了，后面的观察没意义。" Red
    & sc.exe delete $ServiceName | Out-Null
    Remove-Item $tmpDir -Recurse -Force -ErrorAction SilentlyContinue
    exit 1
}

# ---------- 观察窗口 ----------
Say ""
Say "--- 观察中（每 $IntervalSec 秒一次，共 $Seconds 秒）---" Cyan
Say "    现在去游戏里走动、开枪、切背包。注意看：BE 弹窗 / 被踢 / 掉线 / 卡顿 / 崩溃"
Say ""

$gamePid0 = if ($game) { $game.Id } else { 0 }
$lastTitle = ''
$ended = $false
$sw = [Diagnostics.Stopwatch]::StartNew()
while ($sw.Elapsed.TotalSeconds -lt $Seconds) {
    Start-Sleep -Seconds $IntervalSec
    $left = [int]($Seconds - $sw.Elapsed.TotalSeconds)
    if ($left -lt 0) { $left = 0 }

    $g = Get-Process -Name 'cuisine_royale' -ErrorAction SilentlyContinue | Select-Object -First 1
    $d = Get-CimInstance Win32_SystemDriver -ErrorAction SilentlyContinue | Where-Object { $_.Name -eq 'BEDaisy' }
    $s = & sc.exe query $ServiceName 2>&1 | Out-String
    $alive = ($s -match 'RUNNING')

    $gState = if (-not $g) { '游戏进程消失！' }
              elseif ($gamePid0 -and $g.Id -ne $gamePid0) { "游戏重启了（新 PID $($g.Id)）" }
              else { "PID $($g.Id) 在跑" }

    $bState = if ($d) { $d.State } else { '不在' }
    $title = if ($g) { $g.MainWindowTitle } else { '' }
    $titleMark = if ($title -and $title -ne $lastTitle) { " | 标题: $title" } else { '' }
    if ($title) { $lastTitle = $title }

    $color = if ($alive -and $g) { 'Gray' } else { 'Red' }
    Say (" [{0,3}s后] 驱动:{1} | BE:{2} | {3}{4}" -f $left, ($(if ($alive) { 'RUNNING' } else { '已被卸载/停止' })), $bState, $gState, $titleMark) $color

    if (-not $g) {
        Say " >>> 游戏进程没了。可能是崩溃或被 BE 终止 —— 记下时间点。" Red
        $ended = $true
        break
    }
}

# ---------- 收尾 ----------
Say ""
Say "--- 清理 ---" Cyan
& sc.exe stop $ServiceName | Out-Null
Start-Sleep -Milliseconds 500
& sc.exe delete $ServiceName | Out-Null
Remove-Item $tmpDir -Recurse -Force -ErrorAction SilentlyContinue
Say " 服务已删除、临时文件已清理"

# ---------- 日志 ----------
Say ""
Say "--- 这段时间的系统日志 ---" Cyan
$since = $t0.AddMinutes(-1)
try {
    Get-WinEvent -FilterHashtable @{ LogName = 'System'; StartTime = $since } -ErrorAction Stop |
        Where-Object { $_.Id -in 7000, 7001, 7023, 7026, 7034, 7045 } |
        Select-Object TimeCreated, Id, @{n = 'Msg'; e = { ($_.Message -replace "`r?`n", ' ') }} |
        Format-List | Out-String | Write-Host
} catch { Say " 读系统日志失败: $($_.Exception.Message)" }

try {
    Get-WinEvent -LogName 'Microsoft-Windows-CodeIntegrity/Operational' -MaxEvents 40 -ErrorAction Stop |
        Where-Object { $_.TimeCreated -ge $since } |
        Select-Object TimeCreated, Id, @{n = 'Msg'; e = { ($_.Message -replace "`r?`n", ' ') }} |
        Format-List | Out-String | Write-Host
} catch { }

# ---------- 结论 ----------
Say ""
Say "==========================================================" Cyan
Say " 怎么读这个结果" Cyan
Say "==========================================================" Cyan
Say " · 全程驱动 RUNNING + 游戏一直在 + 没弹窗  → 这次加载没触发可见反应"
Say "   注意：BE 的封禁经常是延迟的（赛季清算/批量处理），当下没事 ≠ 永久没事"
Say " · 游戏进程消失 / 被踢回桌面 / 出现 BE 警告     → 被检测到了，签名这条路不通"
Say " · 驱动自己被停掉（RUNNING 变 STOPPED）        → BE 主动卸载了你的驱动"
Say ""
