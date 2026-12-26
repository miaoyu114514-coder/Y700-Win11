# Build matched test and restore copies only. Never mount or change the source ESP.
param([Parameter(Mandatory=$true)][string]$EspCopy)
$ErrorActionPreference='Stop'
$src=(Resolve-Path -LiteralPath $EspCopy).Path
$expected='F70FE61CB9451C9D05DB8E55D36AB68D7688A53703657E0E8630339A1024157C'
$loader=Join-Path $PSScriptRoot 'Boot\Y7Drivers.efi'
if ((Get-FileHash -LiteralPath $loader -Algorithm SHA256).Hash -ne '@EFI_HASH@') { throw 'Incorrect pilot EFI' }
$usb=Join-Path $src 'EFI\Boot\UsbHostBoot.efi'
$real=Join-Path $src 'EFI\Boot\bootmgfw_real.efi'
if ((Get-FileHash -LiteralPath $usb -Algorithm SHA256).Hash -ne $expected) { throw 'Unknown USB loader, stop and check the boot chain' }
if ((Get-Item -LiteralPath $real).Length -lt 1MB) { throw 'Check bootmgfw_real.efi before proceeding' }
$paths=@('EFI\Boot\bootaa64.efi','EFI\Microsoft\Boot\bootmgfw.efi')
foreach ($path in $paths) {
    if ((Get-FileHash -LiteralPath (Join-Path $src $path) -Algorithm SHA256).Hash -ne $expected) {
        throw "Unexpected $path. No output created."
    }
}
$output=Join-Path $PSScriptRoot ('BootCopies-'+(Get-Date -Format 'yyyyMMdd-HHmmss'))
if (Test-Path -LiteralPath $output) { throw 'Output exists' }
foreach ($mode in 'Restore','Test') {
    foreach ($path in $paths) {
        $from=if ($mode -eq 'Test') { $loader } else { Join-Path $src $path }
        $to=Join-Path (Join-Path $output $mode) $path
        New-Item -ItemType Directory -Path (Split-Path -Parent $to) | Out-Null
        Copy-Item -LiteralPath $from -Destination $to
        if ((Get-FileHash -LiteralPath $to).Hash -ne (Get-FileHash -LiteralPath $from).Hash) { throw 'Copy verification failed' }
    }
}
Write-Host "Created local Test and Restore folders in $output. No ESP was modified."
