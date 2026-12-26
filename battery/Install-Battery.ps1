#Requires -RunAsAdministrator
# TB322FU only. Installs the battery driver in the running OS. No EFI or BCD edits.
param([switch]$TrustBatteryTestCertificate)
$ErrorActionPreference='Stop'
if ($env:PROCESSOR_ARCHITECTURE -ne 'ARM64' -or (Test-Path 'HKLM:\SYSTEM\CurrentControlSet\Control\MiniNT')) {
    throw 'Use the native elevated Windows 11 ARM64 PowerShell on the tablet.'
}
$devices=@(Get-PnpDevice -PresentOnly | Where-Object { $_.InstanceId -like 'ACPI\YLEN7004\*' })
if ($devices.Count -ne 1) { throw 'Expected one ACPI\YLEN7004. Check the BT00 boot entry first. No installation.' }
if ((Get-ItemPropertyValue -LiteralPath 'HKLM:\SYSTEM\CurrentControlSet\Services\partmgr\Parameters' -Name SanPolicy) -ne 4) {
    throw 'Unexpected SanPolicy. No installation.'
}
foreach ($i in 1..5) {
    $disk=Get-Disk -Number $i
    if ($disk.IsOffline -ne $true -or $disk.IsReadOnly -ne $true) { throw "Check protection of Disk $i. No installation." }
}
$expected=@{
    'Y700-Battery-Test.cer'='@CERT@'
    'Battery\Y700Battery.inf'='@INF@'
    'Battery\Y700Battery.sys'='@SYS@'
    'Battery\y700battery.cat'='@CAT@'
    'Y700BatteryCheck.exe'='@EXE@'
}
foreach ($file in $expected.Keys) {
    if ((Get-FileHash -LiteralPath (Join-Path $PSScriptRoot $file) -Algorithm SHA256).Hash -ne $expected[$file]) {
        throw "Package mismatch: $file"
    }
}
$missing=@('Root','TrustedPublisher' | Where-Object { !(Test-Path "Cert:\LocalMachine\$_\@THUMB@") })
if ($missing.Count -and !$TrustBatteryTestCertificate) {
    throw 'Battery test certificate not installed. Verify package and test mode first. See README.'
}
foreach ($store in $missing) {
    Import-Certificate -FilePath (Join-Path $PSScriptRoot 'Y700-Battery-Test.cer') -CertStoreLocation "Cert:\LocalMachine\$store" | Out-Null
}
& "$env:windir\System32\pnputil.exe" /add-driver (Join-Path $PSScriptRoot 'Battery\Y700Battery.inf') /install
if ($LASTEXITCODE -eq 3010) { Write-Warning 'Restart requested by Windows. No automatic reboot.'; return }
if ($LASTEXITCODE) { throw "PnPUtil exit $LASTEXITCODE" }
Start-Sleep -Seconds 10
$dev=Get-PnpDevice -InstanceId $devices[0].InstanceId
$dev | Format-List Status, FriendlyName, InstanceId, Problem
Start-Process -FilePath (Join-Path $PSScriptRoot 'Y700BatteryCheck.exe') -Wait
if ($dev.Status -ne 'OK') { throw 'Package staged but the device is not started. Save the diagnostic report.' }
