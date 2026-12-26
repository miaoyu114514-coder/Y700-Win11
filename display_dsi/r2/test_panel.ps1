# Run in a dedicated powershell.exe. No registry reads/writes or device actions.
$ErrorActionPreference='Stop'
Import-Module Microsoft.PowerShell.Management
Import-Module Microsoft.PowerShell.Utility
$fixture = @{
    version = '32.0.141.401'
    device = 'Lenovo Legion Y700 Gen 4'
    old = [IO.File]::ReadAllText("$PSScriptRoot\Original.xml")
    new = [IO.File]::ReadAllText("$PSScriptRoot\Wake-r2.xml")
    aml = [IO.File]::ReadAllBytes("$PSScriptRoot\..\..\out\auxos-y700\live_dsdt.aml")
    driver = '\SystemRoot\System32\DriverStore\FileRepository\qcdx8750.inf_arm64_942a22ee4fb54de2\qcdxkm8750.sys'
    ext = "$env:SystemRoot\System32\DriverStore\FileRepository\qcom_qcdxext.inf_arm64_c1939533930603f4\qcdxkmext8750_piano.bin"
    gpu = '{4d36e968-e325-11ce-bfc1-08002be10318}\0001'
    writes = 0
    offline = $false
}
$fixture.value = $fixture.old
$testPath = "$PSScriptRoot\Panel.ps1"
function Get-ItemPropertyValue($LiteralPath, $Name) {
    switch ($Name) {
        SystemProductName { $fixture.device }
        Driver { $fixture.gpu }
        '00000000' { ,$fixture.aml }
        ImagePath { $fixture.driver }
        Current { 2 }
        default { throw "Unexpected $Name" }
    }
}
function Get-ItemProperty($LiteralPath) {
    [pscustomobject]@{DriverVersion=$fixture.version;AcpiExtFile=$fixture.ext}
}
function Get-FileHash($LiteralPath, $Algorithm) {
    if ($LiteralPath -eq $fixture.ext) { $source = '02-Y700PlatformDisplay\qcdxkmext8750_piano.bin' }
    elseif ($LiteralPath -like '*\qcdxkm8750.sys') { $source = '01-Adreno830\qcdxkm8750.sys' }
    else { throw 'Unexpected mock file' }
    Microsoft.PowerShell.Utility\Get-FileHash -LiteralPath "$PSScriptRoot\..\..\out\y700-adreno830-401\$source" -Algorithm $Algorithm
}
function Get-Item($LiteralPath) {
    $obj = New-Object PSObject
    $obj | Add-Member ScriptMethod GetValueKind {param($name) [Microsoft.Win32.RegistryValueKind]::String}
    $obj | Add-Member ScriptMethod GetValue {param($name) $fixture.value}
    return $obj
}
function Set-ItemProperty($LiteralPath,$Name,$Value,$Type,$ErrorAction) {
    $prefix = if ($fixture.offline) {'HKLM:\Y700DsiOffline\ControlSet002'} else {'HKLM:\SYSTEM\CurrentControlSet'}
    if ($LiteralPath -ne "$prefix\Control\Class\$($fixture.gpu)\Miniport\DISPLAY\Config" -or
        $Name -ne '_ROM' -or $Type -ne 'String') {throw 'Wrong write target'}
    $fixture.value = $Value
    $fixture.writes++
}
function Assert-DsiState($expected,$count) {
    if ($fixture.value -cne $expected -or $fixture.writes -ne $count) { throw 'Mock state mismatch' }
}
function Confirm-DsiRefusal($action,$reason) {
    $count = $fixture.writes
    $prior = $fixture.value
    try { & $testPath -Action $action; throw 'Did not refuse' }
    catch { if ($_.Exception.Message -notlike "$reason*") {throw} }
    Assert-DsiState $prior $count
    Write-Output "Refused $action - $reason"
}
$arch = $env:PROCESSOR_ARCHITECTURE
try {
    $env:PROCESSOR_ARCHITECTURE = 'ARM64'
    & $testPath
    Assert-DsiState $fixture.old 0
    $fixture.aml = [IO.File]::ReadAllBytes("$PSScriptRoot\..\..\out\dsi-work\stage-r1-10397.aml")
    & $testPath -Action Check
    Assert-DsiState $fixture.old 0
    & $testPath -Action Stage
    Assert-DsiState $fixture.new 1
    & $testPath -Action Stage
    Assert-DsiState $fixture.new 1
    & $testPath -Action Restore
    & $testPath -Action Restore
    Assert-DsiState $fixture.old 2
    $fixture.value = $fixture.new
    $fixture.offline = $true
    & $testPath -Action RestoreOffline
    Assert-DsiState $fixture.old 3
    $fixture.offline = $false
    $fixture.aml[42] = $fixture.aml[42] -bxor 1
    Confirm-DsiRefusal Stage 'ACPI changed'
    $fixture.aml[42] = $fixture.aml[42] -bxor 1
    $fixture.version = '32.0.141.402'
    Confirm-DsiRefusal Stage 'Wrong display driver'
    $fixture.value = [IO.File]::ReadAllText("$PSScriptRoot\..\Wake-r1.xml")
    Confirm-DsiRefusal Stage 'Unknown profile'
    Confirm-DsiRefusal Restore 'Unknown profile'
    Confirm-DsiRefusal RestoreOffline 'Unknown profile'
    $fixture.device = 'Other'
    Confirm-DsiRefusal Stage 'Only for'
    Write-Output 'PASS: simulated Check, Stage, Restore, RestoreOffline, idempotence and guard refusals.'
} finally { $env:PROCESSOR_ARCHITECTURE = $arch }
