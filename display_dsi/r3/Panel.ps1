# Native Windows PowerShell 5.1. Check is read-only. No restart or power actions.
[CmdletBinding()]
param(
    [ValidateSet('Check','Stage','Restore','RestoreOffline')]
    [string]$Action = 'Check'
)
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$originalHash = '7022E315BCFDC0F1DF9E98AF8FB1F3251BC5195F1B7237BC8E490D9354011E57'
$trialHash = 'F5A0EC98A084649E33A27246732BBBF85B7189308B21A6523411001E7F46BC9F'
$amlHash = '8759CFC8D077C708FE614DA2C5FF381FB3C04C2D82F918417DF8FD9100273D45'
# AuxiliaryOS DP adds ECFG/ROE1. GPU0.PCFG and GPU0._ROM match the first build byte for byte.
$dpAmlHash = '29A5E611E1E996BCF60C5DBE97250721FF0ABBE8BE18EC8A6243B8DE08F8B804'
$kmdHash = '5949E773DB2D1C6D43F15D05B6B8C76002FB4088A28F7271D0E49726517B2229'
$extHash = '38F6F331DB6D201CDBD7C8F9D5B389119052021C22C82A2948E27214CC64E51B'

function Get-DsiHash([byte[]]$Data) {
    $sha = [Security.Cryptography.SHA256]::Create()
    try { return [BitConverter]::ToString($sha.ComputeHash($Data)).Replace('-', '') }
    finally { $sha.Dispose() }
}
function Read-DsiProfile([string]$Name, [string]$Expected) {
    $data = [IO.File]::ReadAllBytes((Join-Path $PSScriptRoot $Name))
    if ((Get-DsiHash $data) -ne $Expected) { throw "Unexpected file: $Name" }
    return [Text.Encoding]::UTF8.GetString($data)
}
function Read-DsiValue([string]$Path) {
    $key = Get-Item -LiteralPath $Path
    if ($key.GetValueKind('_ROM') -ne [Microsoft.Win32.RegistryValueKind]::String) {
        throw 'Expected an existing REG_SZ _ROM'
    }
    return $key.GetValue('_ROM')
}
function Test-DsiPlatform([string]$ClassPath) {
    $aml = Get-ItemPropertyValue -LiteralPath 'HKLM:\HARDWARE\ACPI\DSDT\QCOM__\SM8750__\00008750' -Name '00000000'
    if ((Get-DsiHash $aml) -notin @($amlHash, $dpAmlHash)) { throw 'ACPI changed. Recheck PCFG before testing.' }
    $gpu = Get-ItemProperty -LiteralPath $ClassPath
    if ($gpu.DriverVersion -ne '32.0.141.401') { throw 'Wrong display driver' }
    $driver = Get-ItemPropertyValue -LiteralPath 'HKLM:\SYSTEM\CurrentControlSet\Services\QCDX' -Name ImagePath
    $driver = $driver -replace '^\\SystemRoot\\', ($env:SystemRoot + '\')
    $ext = $gpu.AcpiExtFile
    $repo = [regex]::Escape("$env:SystemRoot\System32\DriverStore\FileRepository\")
    if ($driver -notmatch ('^' + $repo + 'qcdx8750\.inf_arm64_[0-9a-f]+\\qcdxkm8750\.sys$') -or
        $ext -notmatch ('^' + $repo + 'qcom_qcdxext\.inf_arm64_[0-9a-f]+\\qcdxkmext8750_piano\.bin$')) {
        throw 'Unexpected QCDX platform file paths'
    }
    if ((Get-FileHash -LiteralPath $driver -Algorithm SHA256).Hash -ne $kmdHash -or
        (Get-FileHash -LiteralPath $ext -Algorithm SHA256).Hash -ne $extHash) {
        throw 'KMD or platform extension changed'
    }
}
function Set-DsiVerifiedValue([string]$Path, [string]$Expected, [string]$Value) {
    if ((Read-DsiValue $Path) -cne $Expected) { throw 'Profile changed during preflight' }
    Set-ItemProperty -LiteralPath $Path -Name '_ROM' -Value $Value -Type String -ErrorAction Stop
    if ((Read-DsiValue $Path) -cne $Value) { throw 'Readback failed. Check _ROM before any restart.' }
}

$original = Read-DsiProfile 'Wake-r2.xml' $originalHash
$ccs = 'HKLM:\SYSTEM\CurrentControlSet'
if ($Action -eq 'RestoreOffline') {
    # Use only the separately mounted SYSTEM hive. Never load or unload one here.
    $root = 'HKLM:\Y700DsiOffline'
    $number = Get-ItemPropertyValue -LiteralPath "$root\Select" -Name Current
    if ($number -lt 1 -or $number -gt 999) { throw 'Invalid offline control set' }
    $ccs = '{0}\ControlSet{1:000}' -f $root, [int]$number
} else {
    $model = Get-ItemPropertyValue -LiteralPath 'HKLM:\HARDWARE\DESCRIPTION\System\BIOS' -Name SystemProductName
    if ($model -ne 'Lenovo Legion Y700 Gen 4' -or $env:PROCESSOR_ARCHITECTURE -ne 'ARM64') {
        throw 'Only for the native ARM64 shell on Lenovo Legion Y700 Gen 4'
    }
}
$instance = Get-ItemPropertyValue -LiteralPath "$ccs\Enum\ACPI\QCOMF18F\0" -Name Driver
if ($instance -notmatch '^\{4d36e968-e325-11ce-bfc1-08002be10318\}\\[0-9]{4}$') {
    throw 'Unexpected GPU class or instance'
}
$class = "$ccs\Control\Class\$instance"
$path = "$class\Miniport\DISPLAY\Config"
$before = Read-DsiValue $path
$hash = Get-DsiHash ([Text.Encoding]::UTF8.GetBytes($before))
if ($hash -notin @($originalHash, $trialHash)) { throw 'Unknown profile. Refusing to overwrite it.' }
if ($Action -in @('Restore', 'RestoreOffline')) {
    # Allow exact rollback after a firmware or driver change. No candidate file required.
    if ($hash -eq $originalHash) { Write-Output 'Wake-r2 already present.'; return }
    Set-DsiVerifiedValue $path $before $original
    Write-Output 'Wake-r2 _ROM restored and verified. No restart requested.'
    return
}
$trial = Read-DsiProfile 'Wake-r3.xml' $trialHash
$oldBlock = "<DSITermSequence>`n 05 28`n FF 14`n 05 10`n FF 50`n</DSITermSequence>"
$newBlock = "<DSITermSequence>`n 05 28`n FF 64`n</DSITermSequence>"
if ($trial -cne $original.Replace($oldBlock,$newBlock)) { throw 'Only the term block may change' }
Test-DsiPlatform $class
$state = if ($hash -eq $originalHash) { 'Wake-r2' } else { 'Wake-r3' }
Write-Output "Matched Y700 .401 / SM8750 PCFG / QCDX extension. Stored profile: $state ($hash)"
if ($Action -eq 'Check' -or $state -eq 'Wake-r3') { return }
Set-DsiVerifiedValue $path $original $trial
Write-Output 'Wake-r3 stored and verified. Activation and physical resume are untested. No restart requested.'
