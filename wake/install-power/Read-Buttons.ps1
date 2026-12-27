# Read only. Querying this file does not start a test, connect the SPMI target,
# reserve a ticket, change an input policy, or restart a device.
$ErrorActionPreference='Stop'
if($env:PROCESSOR_ARCHITECTURE -ne 'ARM64' -or
   (Get-ItemPropertyValue 'HKLM:\HARDWARE\DESCRIPTION\System\BIOS' SystemProductName) -ne 'Lenovo Legion Y700 Gen 4'){
    throw 'Expected Lenovo Legion Y700 Gen 4 ARM64'
}
$root='HKLM:\SYSTEM\CurrentControlSet\Services'
$k=Get-ItemProperty "$root\Y700Keys\Parameters"
$session=Get-ItemProperty "$root\Y700Keys\Parameters\Session" -ErrorAction SilentlyContinue
$h=Get-ItemProperty "$root\Y7Pon\Parameters"
$t=Get-ItemProperty 'HKLM:\HARDWARE\Y700WakeW1' -ErrorAction SilentlyContinue
$boot=Get-WinEvent -FilterHashtable @{LogName='System';ProviderName='Microsoft-Windows-Kernel-General';Id=12} -MaxEvents 1
$drivers=@(foreach($id in 'ACPI\Y7WK0002\0','ROOT\Y700KEYS\0000','ROOT\Y700BRIGHT\0000'){
    $dev=Get-PnpDevice -PresentOnly -InstanceId $id
    $p=@{}
    Get-PnpDeviceProperty -InstanceId $id -KeyName DEVPKEY_Device_DriverInfPath,DEVPKEY_Device_DriverVersion,DEVPKEY_Device_ProblemCode |
        ForEach-Object {$p[$_.KeyName]=$_.Data}
    [pscustomobject]@{Service=$dev.Service;Status=$dev.Status;Code=$p.DEVPKEY_Device_ProblemCode
        Version=$p.DEVPKEY_Device_DriverVersion;Inf=$p.DEVPKEY_Device_DriverInfPath}
})
# Cached initial snapshot fields survive a later inert prepare. Never report
# them as current pending bits. A completed run has its own final snapshot.
$last=$null
if($h.WkSnapshotValid -eq 1){
    $last=$h|Select-Object WkPonType,WkPonHigh,WkPonLow,WkPonEnable,WkPonRaw,WkPonPending,WkPonLatch,WkPonGate,WkApid,WkRouteMatch
}
$closed=$null
if($h.WkFinalValid -eq 1){
    $closed=$h|Select-Object WkPairPassed,WkPonHits,WkMinusDown,WkMinusUp,WkPowerDown,WkPowerUp,WkEndReason,WkFinalGate,WkFinalPending,WkFinalLatch,WkFinalEnable
}
[ordered]@{
    Boot=$boot.RecordId
    Drivers=$drivers
    Buttons=$k|Select-Object Starting,Daily,Mode,Ready,Seen,Stable,Step,Result,Failures,Samples,Reports,Toggles,LampStatus,LampResult,LastBlank,LastLevel
    Session=$session|Select-Object Mode,Confirmed
    Irq=$h|Select-Object WkVersion,WkMode,WkPrepare,WkRawVector,WkSnapshotValid,WkPairArmed,WkGateOwned,WkPonErrors,WkPonRestoreErrors
    PowerTicket=[int]$t.Power
    PowerPassed=[int]$t.PowerPassed
    InitialSnapshot=$last
    EndOfExperiment=$closed
}|ConvertTo-Json -Depth 5
