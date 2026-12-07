#Requires -Version 5.1
#Requires -RunAsAdministrator

$ErrorActionPreference = 'Stop'
$devices = @(Get-PnpDevice -ErrorAction SilentlyContinue | Where-Object {
    $_.FriendlyName -match 'ASIOVADPRO' -or $_.InstanceId -match 'ASIOVADPRO'
})
if ($devices.Count -eq 0) {
    Write-Host '未发现 ASIOVADPRO 设备。'
    exit 0
}

$infNames = @()
foreach ($device in $devices) {
    $property = Get-PnpDeviceProperty -InstanceId $device.InstanceId `
        -KeyName 'DEVPKEY_Device_DriverInfPath' -ErrorAction SilentlyContinue
    if ($property -and $property.Data) {
        $infNames += [string] $property.Data
    }
}

$kitTools = Join-Path ${env:ProgramFiles(x86)} 'Windows Kits\10\Tools'
$devcon = Get-ChildItem -LiteralPath $kitTools -Filter devcon.exe -Recurse -ErrorAction Stop |
    Where-Object { $_.FullName -match '\\x64\\devcon\.exe$' } |
    Sort-Object FullName -Descending |
    Select-Object -First 1
if ($null -eq $devcon) {
    throw '找不到 Windows SDK/WDK 自带的 x64 devcon.exe。'
}

$exitCode = 0
foreach ($device in $devices) {
    & $devcon.FullName remove "@$($device.InstanceId)"
    $exitCode = $LASTEXITCODE
    if ($exitCode -notin @(0, 1)) {
        throw "devcon 删除设备失败，退出码：$exitCode"
    }
}

foreach ($infName in @($infNames | Sort-Object -Unique)) {
    Write-Host "从驱动存储区删除：$infName"
    pnputil.exe /delete-driver $infName /uninstall /force
    if ($LASTEXITCODE -ne 0) {
        Write-Warning "驱动包 $infName 未能完全删除，请在“已安装的驱动程序”中复核。"
    }
}

if ($exitCode -eq 1) {
    Write-Warning 'Windows 报告需要重启才能完成卸载；脚本不会自动重启。'
}
Write-Host '卸载命令已执行。'
