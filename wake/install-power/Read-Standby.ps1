# Read-only assessment of the current boot. No PnP action, power request,
# interrupt ticket, persistent changes or user input.
[CmdletBinding()]
param()
$ErrorActionPreference='Stop'
if($env:PROCESSOR_ARCHITECTURE -ne 'ARM64' -or
   (Get-ItemPropertyValue 'HKLM:\HARDWARE\DESCRIPTION\System\BIOS' SystemProductName) -ne 'Lenovo Legion Y700 Gen 4'){
    throw 'Expected TB322FU ARM64'
}
$svc='HKLM:\SYSTEM\CurrentControlSet\Services'
$node='ACPI\Y7WK0002\0'
$boot=Get-WinEvent -FilterHashtable @{LogName='System';ProviderName='Microsoft-Windows-Kernel-General';Id=12} -MaxEvents 1
$pon=Get-PnpDevice -InstanceId $node -PresentOnly
$version=(Get-PnpDeviceProperty -InstanceId $node -KeyName DEVPKEY_Device_DriverVersion).Data
$pd=(Get-PnpDeviceProperty -InstanceId $node -KeyName DEVPKEY_Device_PowerData).Data
$keys=Get-ItemProperty "$svc\Y700Keys\Parameters"
$test=Get-ItemProperty 'HKLM:\HARDWARE\Y700WakeW2' -ErrorAction SilentlyContinue
$path="$svc\Y7Pon\Parameters"
$consistent=$false
for($j=0;$j -lt 5;$j++){
    $before=(Get-ItemProperty $path).W2Begin
    $regs=Get-ItemProperty $path
    if($null -ne $before -and $before -eq $regs.W2Begin -and $before -eq $regs.W2End -and
        $before -eq (Get-ItemProperty $path).W2Begin){$consistent=$true;break}
    Start-Sleep -Milliseconds 30
}
$selected="*[System[EventRecordID >= $($boot.RecordId) and (EventID=506 or EventID=507 or EventID=41 or EventID=42 or EventID=107) and Provider[@Name='Microsoft-Windows-Kernel-Power']]]"
$ev=@(Get-WinEvent -LogName System -FilterXPath $selected -MaxEvents 12 -ErrorAction SilentlyContinue |
    ForEach-Object {[pscustomobject]@{Id=$_.Id;Record=$_.RecordId;Time=$_.TimeCreated.ToString('o')}})
$display=Get-CimInstance Win32_VideoController|Select-Object ConfigManagerErrorCode,CurrentHorizontalResolution,CurrentVerticalResolution,CurrentRefreshRate
[ordered]@{
    Boot=$boot.RecordId;Now=(Get-Date -Format o);UptimeMs=[Environment]::TickCount
    Pnp=$pon.Status;Version=$version;SnapshotConsistent=$consistent
    PowerState=[BitConverter]::ToUInt32([byte[]]$pd,4)
    Capabilities=[BitConverter]::ToUInt32([byte[]]$pd,8)
    Ticket=[int]$test.Power;PreviousCheck=[int]$test.PowerPassed
    Keys=$keys|Select-Object Starting,Daily,Mode,Ready,Stable,Step,Failures,Result,Toggles,Reports,LastBlank,LastLevel,PowerDown,PowerUp,WkGuardVersion,WkScreenEpoch
    Driver=$regs|Select-Object WkVersion,WkMode,WkPrepare,WkStep,WkWakeHint,WkRawVector,WkSnapshotValid,W2*
    PowerEvents=$ev;Display=$display
}|ConvertTo-Json -Depth 5 -Compress
