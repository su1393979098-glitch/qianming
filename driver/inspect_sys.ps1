# inspect_sys.ps1 —— 装之前先“看一眼”一个来源不明的 .sys
#
#   powershell -ExecutionPolicy Bypass -File inspect_sys.ps1 -Path .\blank_from_seller.sys
#
# 做四件事（纯静态，不加载、不执行）：
#   1) 基本信息：机器类型 / 入口 / 节表 / 大小
#   2) 导入表：它调了哪些内核 API（这是最能说明“它想干什么”的东西）
#   3) 高危 API 标记
#   4) 字符串抽样：设备名、注册表路径、URL、可疑词

param([Parameter(Mandatory = $true)][string]$Path)

$ErrorActionPreference = 'Stop'
if (-not (Test-Path $Path)) { Write-Host "[!] 文件不存在" -ForegroundColor Red; exit 1 }

$b = [IO.File]::ReadAllBytes((Resolve-Path $Path))
function U16([int]$o) { if ($o + 2 -gt $b.Length) { return 0 }; return [BitConverter]::ToUInt16($b, $o) }
function U32([int]$o) { if ($o + 4 -gt $b.Length) { return 0 }; return [BitConverter]::ToUInt32($b, $o) }

Write-Host "=========================================================="
Write-Host " file : $((Resolve-Path $Path).Path)"
Write-Host " size : $($b.Length) bytes"
Write-Host " sha256: $((Get-FileHash $Path -Algorithm SHA256).Hash)"

if ($b[0] -ne 0x4D -or $b[1] -ne 0x5A) { Write-Host "[!] 不是 PE 文件" -ForegroundColor Red; exit 1 }
$lfanew = U32 0x3C
if ($b[$lfanew] -ne 0x50 -or $b[$lfanew + 1] -ne 0x45) { Write-Host "[!] PE 头损坏" -ForegroundColor Red; exit 1 }

$machine = U16 ($lfanew + 4)
$numSec = U16 ($lfanew + 6)
$optSize = U16 ($lfanew + 20)
$chars = U16 ($lfanew + 22)
$optOff = $lfanew + 24
$magic = U16 $optOff
$entry = U32 ($optOff + 16)

$machineName = switch ($machine) { 0x8664 { 'x64' } 0x14c { 'x86' } 0xAA64 { 'ARM64' } default { "0x{0:X}" -f $machine } }
$driver = ($chars -band 0x2000) -ne 0
Write-Host " machine: $machineName"
Write-Host " type   : $(if ($driver) { '内核驱动 (IMAGE_FILE_DRIVER)' } else { '用户态模块 / DLL' })"
Write-Host " entry  : 0x$('{0:X}' -f $entry)"
Write-Host " sections: $numSec"

# ---- 节表 ----
$secOff = $optOff + $optSize
$sections = @()
for ($i = 0; $i -lt $numSec; $i++) {
    $s = $secOff + $i * 40
    $name = [Text.Encoding]::ASCII.GetString($b, $s, 8).Trim([char]0, ' ')
    $vsz = U32 ($s + 8); $va = U32 ($s + 12); $rawSize = U32 ($s + 16); $rawPtr = U32 ($s + 20)
    $sections += [pscustomobject]@{ Name = $name; VA = $va; VSize = $vsz; RawPtr = $rawPtr; RawSize = $rawSize }
}
Write-Host "--- sections ---"
$sections | Format-Table -AutoSize | Out-String | Write-Host

function RvaToOff([uint32]$rva) {
    foreach ($s in $sections) {
        if ($rva -ge $s.VA -and $rva -lt ($s.VA + [Math]::Max($s.VSize, $s.RawSize))) {
            return [int]($s.RawPtr + ($rva - $s.VA))
        }
    }
    return -1
}

# ---- 导入表 ----
$isPe32Plus = ($magic -eq 0x20B)
$ddOff = if ($isPe32Plus) { $optOff + 112 } else { $optOff + 96 }
$impRva = U32 ($ddOff + 8)     # DataDirectory[1] = Import
$impSize = U32 ($ddOff + 12)

$imports = @{}
Write-Host "--- imports ---"
if ($impRva -eq 0) {
    Write-Host " (没有导入表：可能是一个“什么都不做”的驱动，也可能是手工构造的)"
} else {
    $off = RvaToOff $impRva
    for ($i = 0; $i -lt 64 -and $off -gt 0; $i++) {
        $d = $off + $i * 20
        if ($d + 20 -gt $b.Length) { break }
        $nameRva = U32 $d
        $firstThunk = U32 ($d + 16)
        if ($nameRva -eq 0 -and $firstThunk -eq 0) { break }
        $nameOff = RvaToOff $nameRva
        $dll = if ($nameOff -gt 0) { [Text.Encoding]::ASCII.GetString($b, $nameOff, [Math]::Min(64, $b.Length - $nameOff)).Split([char]0)[0] } else { '?' }
        $funcs = @()
        $tOff = RvaToOff $firstThunk
        for ($k = 0; $tOff -gt 0 -and $k -lt 512; $k++) {
            $ent = if ($isPe32Plus) { [BitConverter]::ToUInt64($b, $tOff + $k * 8) } else { [BitConverter]::ToUInt32($b, $tOff + $k * 4) }
            if ($ent -eq 0) { break }
            $hintOff = RvaToOff ([uint32](($ent -band 0x7FFFFFFFFFFFFFFF) + 2))
            if ($hintOff -gt 0 -and $hintOff -lt $b.Length) {
                $fn = [Text.Encoding]::ASCII.GetString($b, $hintOff, [Math]::Min(96, $b.Length - $hintOff)).Split([char]0)[0]
                if ($fn) { $funcs += $fn }
            } else { $funcs += ('ord#' + ($ent -band 0xFFFF)) }
        }
        $imports[$dll] = $funcs
        Write-Host (" {0}  ({1} 个函数)" -f $dll, $funcs.Count)
        if ($funcs.Count) { Write-Host ("    " + (($funcs | Sort-Object) -join ', ')) }
    }
}

# ---- 高危 API ----
$risky = @{
    'KeStackAttachProcess'         = '挂到别的进程上下文（读写别人内存的常见手法）'
    'PsLookupProcessByProcessId'   = '按 pid 找进程（同上）'
    'MmCopyVirtualMemory'          = '跨进程内存拷贝'
    'IoCreateDevice'               = '建设备对象（给用户态留入口）'
    'IoCreateSymbolicLink'         = '建符号链接（用户态可打开）'
    'ObRegisterCallbacks'          = '注册对象回调（能拦别人开句柄）'
    'PsSetCreateProcessNotifyRoutine' = '进程回调（监控全系统）'
    'PsSetLoadImageNotifyRoutine'  = '模块加载回调（监控全系统）'
    'ZwTerminateProcess'           = '结束进程'
    'KeBugCheck'                   = '主动蓝屏'
    'ZwWriteFile'                  = '写文件（可能落地持久化）'
    'ZwSetValueKey'                = '改注册表（可能做持久化）'
    'WskSocket'                    = '内核网络套接字（可能是后门）'
    'IoGetDeviceObjectPointer'     = '拿别的设备对象（可能做键盘/磁盘转发）'
    'MmMapIoSpace'                 = '映射物理内存'
    'MmGetPhysicalAddress'         = '取物理地址'
}
$allFuncs = @()
foreach ($k in $imports.Keys) { $allFuncs += $imports[$k] }

Write-Host "--- risky API hits ---"
$hit = $false
foreach ($r in $risky.Keys) {
    if ($allFuncs -contains $r) {
        $hit = $true
        Write-Host (" [HIT] {0,-34} {1}" -f $r, $risky[$r]) -ForegroundColor Yellow
    }
}
if (-not $hit) { Write-Host " 没有命中上面的高危 API 列表" -ForegroundColor Green }

# ---- 字符串 ----
$ascii = [Text.Encoding]::ASCII.GetString($b)
$wide = [Text.Encoding]::Unicode.GetString($b)
$words = [regex]::Matches($ascii, '[ -~]{6,}') | ForEach-Object { $_.Value }
$wwords = [regex]::Matches($wide, '[ -~]{5,}') | ForEach-Object { $_.Value }

$interesting = ($words + $wwords) | Where-Object {
    $_ -match '\\\\Device|\\\\DosDevices|\\\\Registry|Machine\\\\|System32|\.sys|\.exe|http|https|\\\\\.\\|Fuck|Cheat|Inject|Rootkit|hid|keyboard|password'
} | Select-Object -Unique -First 40

Write-Host "--- strings (interesting) ---"
if ($interesting) { $interesting | ForEach-Object { Write-Host "  $_" } } else { Write-Host "  (没有明显可疑字符串)" }

Write-Host "=========================================================="
Write-Host " 结论要靠你判断，但三条经验："
Write-Host "  1) 有 ObRegisterCallbacks / PsSetCreateProcessNotifyRoutine → 它在监控系统，不只是读写"
Write-Host "  2) 有 ZwWriteFile / ZwSetValueKey / WskSocket → 可能做持久化或联网，别在主机的正式系统里装"
Write-Host "  3) 一个“空白驱动”应该几乎不导入什么 API；导入一大堆就很可疑"
