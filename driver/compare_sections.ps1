# compare_sections.ps1 —— 比对外包签名的 .sys 有没有被改过
#
#   签名会改动整个文件的哈希（尾部多出签名 blob），所以不能拿 SHA256 比对。
#   正确做法：比对各节（.text/.rdata/.data/...）的原始字节哈希。
#
#   powershell -ExecutionPolicy Bypass -File compare_sections.ps1 `
#       -Original .\crsed_rw_unsigned.sys -Signed .\crsed_rw_signed.sys

param(
    [Parameter(Mandatory = $true)][string]$Original,
    [Parameter(Mandatory = $true)][string]$Signed
)

$ErrorActionPreference = 'Stop'
foreach ($f in @($Original, $Signed)) {
    if (-not (Test-Path $f)) { Write-Host "[!] 文件不存在: $f" -ForegroundColor Red; exit 1 }
}

function Get-PeSections([string]$path) {
    $bytes = [IO.File]::ReadAllBytes((Resolve-Path $path))
    if ($bytes.Length -lt 0x100 -or $bytes[0] -ne 0x4D -or $bytes[1] -ne 0x5A) { throw "$path 不是 PE" }
    $lf = [BitConverter]::ToUInt32($bytes, 0x3C)
    $numSec = [BitConverter]::ToUInt16($bytes, $lf + 6)
    $optSize = [BitConverter]::ToUInt16($bytes, $lf + 20)
    $secOff = $lf + 24 + $optSize
    $list = @()
    for ($i = 0; $i -lt $numSec; $i++) {
        $s = $secOff + $i * 40
        $name = [Text.Encoding]::ASCII.GetString($bytes, $s, 8).Trim([char]0, ' ')
        $vsize = [BitConverter]::ToUInt32($bytes, $s + 8)
        $rawPtr = [BitConverter]::ToUInt32($bytes, $s + 20)
        $rawSize = [BitConverter]::ToUInt32($bytes, $s + 16)
        if ($rawPtr -eq 0 -or $rawSize -eq 0) { continue }
        if ($rawPtr + $rawSize -gt $bytes.Length) { $rawSize = $bytes.Length - $rawPtr }
        $slice = New-Object byte[] $rawSize
        [Array]::Copy($bytes, $rawPtr, $slice, 0, $rawSize)
        $sha = [Security.Cryptography.SHA256]::Create().ComputeHash($slice)
        $list += [pscustomobject]@{
            Name    = $name
            VSize   = $vsize
            RawSize = $rawSize
            Hash    = ([BitConverter]::ToString($sha) -replace '-', '')
        }
    }
    return $list
}

Write-Host "=========================================================="
Write-Host " original : $((Resolve-Path $Original).Path)  ($((Get-Item $Original).Length) B)"
Write-Host " signed   : $((Resolve-Path $Signed).Path)  ($((Get-Item $Signed).Length) B)"
Write-Host "=========================================================="

$a = Get-PeSections $Original
$b = Get-PeSections $Signed

$same = 0; $diff = 0; $missing = 0
Write-Host (" {0,-10} {1,-12} {2}" -f '节', '结果', '说明')
Write-Host " ----------------------------------------------------------"
foreach ($sa in $a) {
    $sb = $b | Where-Object { $_.Name -eq $sa.Name } | Select-Object -First 1
    if (-not $sb) {
        Write-Host (" {0,-10} {1,-12} 签名后的文件里没有这一节！" -f $sa.Name, '缺失') -ForegroundColor Red
        $missing++
        continue
    }
    if ($sb.Hash -eq $sa.Hash) {
        Write-Host (" {0,-10} {1,-12} hash 一致" -f $sa.Name, 'OK') -ForegroundColor Green
        $same++
    } else {
        Write-Host (" {0,-10} {1,-12} hash 不一致！size {2} -> {3}" -f $sa.Name, 'CHANGED', $sa.RawSize, $sb.RawSize) -ForegroundColor Red
        Write-Host ("    original: {0}" -f $sa.Hash)
        Write-Host ("    signed  : {0}" -f $sb.Hash)
        $diff++
    }
}

# 签名后新增的节（正常不该有）
foreach ($sb in $b) {
    if (-not ($a | Where-Object { $_.Name -eq $sb.Name })) {
        Write-Host (" {0,-10} {1,-12} 原始文件里没有，签名后多出来了" -f $sb.Name, '新增') -ForegroundColor Yellow
    }
}

Write-Host "=========================================================="
if ($diff -eq 0 -and $missing -eq 0) {
    Write-Host " 结论：所有节的字节和原来一致 —— 对方只加了签名，没改代码。" -ForegroundColor Green
    Write-Host " 下一步：verify_sign.ps1 看证书，然后 try_load.ps1 试加载。"
}
else {
    Write-Host " 结论：有节被动过。这个 .sys 不要用！" -ForegroundColor Red
    Write-Host " 要求对方解释，或让他重签一份“只签名、不改文件”的。"
}
