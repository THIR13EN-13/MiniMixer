#Requires -Version 5.1
#Requires -RunAsAdministrator

$ErrorActionPreference = 'Stop'
$driverDirectory = Join-Path $PSScriptRoot 'Driver'
$inf = Join-Path $driverDirectory 'asiovadpro.inf'

foreach ($extension in @('inf', 'sys', 'cat')) {
    $path = Join-Path $driverDirectory "asiovadpro.$extension"
    if (-not (Test-Path -LiteralPath $path)) {
        throw "缺少驱动文件：$path"
    }
}

foreach ($extension in @('sys', 'cat')) {
    $signature = Get-AuthenticodeSignature -LiteralPath (Join-Path $driverDirectory "asiovadpro.$extension")
    if ($signature.Status -ne 'Valid') {
        throw "asiovadpro.$extension 签名验证失败：$($signature.Status)"
    }
}

$existing = Get-PnpDevice -ErrorAction SilentlyContinue | Where-Object {
    $_.FriendlyName -match 'ASIOVADPRO' -or $_.InstanceId -match 'ASIOVADPRO'
}
if ($existing) {
    Write-Host 'ASIOVADPRO 设备已存在，不再重复安装：'
    $existing | Select-Object Status, FriendlyName, InstanceId | Format-Table -AutoSize
    exit 0
}

$kitTools = Join-Path ${env:ProgramFiles(x86)} 'Windows Kits\10\Tools'
$devcon = Get-ChildItem -LiteralPath $kitTools -Filter devcon.exe -Recurse -ErrorAction Stop |
    Where-Object { $_.FullName -match '\\x64\\devcon\.exe$' } |
    Sort-Object FullName -Descending |
    Select-Object -First 1
if ($null -eq $devcon) {
    throw '找不到 Windows SDK/WDK 自带的 x64 devcon.exe。'
}

Write-Host "使用驱动：$inf"
Write-Host "使用工具：$($devcon.FullName)"
& $devcon.FullName install $inf '*ASIOVADPRO'
$exitCode = $LASTEXITCODE
if ($exitCode -notin @(0, 1)) {
    throw "devcon 安装失败，退出码：$exitCode"
}
if ($exitCode -eq 1) {
    Write-Warning 'Windows 报告需要重启才能完成安装；脚本不会自动重启。'
}

Start-Sleep -Seconds 2
Get-PnpDevice -ErrorAction SilentlyContinue | Where-Object {
    $_.FriendlyName -match 'ASIOVADPRO' -or $_.InstanceId -match 'ASIOVADPRO'
} | Select-Object Status, FriendlyName, InstanceId | Format-Table -AutoSize

Write-Host '安装命令已执行。请检查 ASIOVADPRO 的 Speakers 和 Mix 音频端点。'
