# verify_sign.ps1 —— 验一个 .sys 的签名到底“是什么签名”
#
#   powershell -ExecutionPolicy Bypass -File verify_sign.ps1 -Path .\crsed_rw.sys
#
# 判读重点：
#   1) SHA256 是否和你发出去的那份一致（防对方改你的驱动）
#   2) NotBefore 早于 2015-07-29 → 老式交叉签名（靠“安全启动关闭”这个例外）
#   3) 是否被吊销（certutil -urlfetch 会联网查 CRL/OCSP）
#   4) 签名主体是不是个不认识的个人/公司

param(
    [Parameter(Mandatory = $true)][string]$Path,
    [string]$ExpectSha256 = ""
)

$ErrorActionPreference = 'Continue'

if (-not (Test-Path $Path)) { Write-Host "[!] 文件不存在: $Path" -ForegroundColor Red; exit 1 }

$f = Get-Item $Path
$hash = (Get-FileHash $Path -Algorithm SHA256).Hash

Write-Host "==============================================="
Write-Host " file      : $($f.FullName)"
Write-Host " size      : $($f.Length) bytes"
Write-Host " SHA256    : $hash"
if ($ExpectSha256) {
    if ($hash -ieq $ExpectSha256) {
        Write-Host " hash check: OK（和原始一致，对方没改）" -ForegroundColor Green
    } else {
        Write-Host " hash check: MISMATCH！（对方改过这个文件，别用）" -ForegroundColor Red
    }
}

$sig = Get-AuthenticodeSignature -FilePath $Path
Write-Host "-----------------------------------------------"
Write-Host " status    : $($sig.Status)"
Write-Host " message   : $($sig.StatusMessage)"

$c = $sig.SignerCertificate
if ($c) {
    Write-Host " subject   : $($c.Subject)"
    Write-Host " issuer    : $($c.Issuer)"
    Write-Host " notBefore : $($c.NotBefore)"
    Write-Host " notAfter  : $($c.NotAfter)"
    Write-Host " thumbprint: $($c.Thumbprint)"

    $cut = Get-Date '2015-07-29'
    if ($c.NotBefore -lt $cut) {
        Write-Host " -> 老式交叉签名证书（2015-07-29 之前签发）" -ForegroundColor Yellow
        Write-Host "    它依赖「安全启动关闭」这个官方例外才加载；微软正在逐个拉黑这类证书。"
    } else {
        Write-Host " -> 2015-07-29 之后签发：可能是微软 attestation/WHQL，也可能是别的"
    }
} else {
    Write-Host " SignerCertificate: 无（这个文件根本没签上）" -ForegroundColor Red
}

Write-Host "-----------------------------------------------"
Write-Host " signtool verify:"
$signtool = Get-ChildItem "${env:ProgramFiles(x86)}\Windows Kits\10\bin" -Recurse -Filter signtool.exe -ErrorAction SilentlyContinue |
            Where-Object { $_.FullName -match 'x64' } | Select-Object -First 1
if ($signtool) {
    & $signtool.FullName verify /v /pa $Path
} else {
    Write-Host " (没装 Windows SDK，跳过 signtool；下面用 certutil 代替)"
}

Write-Host "-----------------------------------------------"
Write-Host " certutil -verify -urlfetch（含吊销检查）:"
certutil -verify -urlfetch $Path

Write-Host "==============================================="
Write-Host " 记住：以上只证明「签名合法 / 未被吊销」，"
Write-Host " 证明不了「BEDaisy 不会记录这次加载」。"
