# Pure status by default. Reserving one start only touches a volatile key.
# No PnP, service, power, ACPI table, certificate or EFI changes.
[CmdletBinding(SupportsShouldProcess=$true)]
param(
    [ValidateSet('Power','Bluetooth')][string]$Source='Power',
    [ValidateSet('Status','Inspect','Desktop','Wake','Cancel')][string]$Step='Status',
    [switch]$Reserve,
    [switch]$SelfTest
)
$ErrorActionPreference='Stop'
$code=@{Inspect=1;Desktop=2;Wake=3}
function Test-WakePrerequisite([int]$Requested,[int]$Passed,[bool]$Bound,[bool]$Busy,[bool]$Ready){
    if(!$Bound -or $Requested -notin 1,2,3){return $false}
    if($Requested -eq 1){return $true}
    if($Busy -or $Passed -ne $Requested-1){return $false}
    return $Requested -eq 2 -or $Ready
}
if($SelfTest){
    if($Reserve){throw 'No reservation in self-test'}
    if(Test-WakePrerequisite 1 0 $false $false $true){throw 'missing device'}
    if(!(Test-WakePrerequisite 1 0 $true $true $false)){throw 'inspection'}
    if(Test-WakePrerequisite 2 0 $true $false $true){throw 'bypassed inspection'}
    if(Test-WakePrerequisite 2 1 $true $true $true){throw 'duplicate owner'}
    if(!(Test-WakePrerequisite 2 1 $true $false $false)){throw 'desktop'}
    if(Test-WakePrerequisite 3 1 $true $false $true){throw 'bypassed desktop'}
    if(Test-WakePrerequisite 3 2 $true $false $false){throw 'unverified guard'}
    if(!(Test-WakePrerequisite 3 2 $true $false $true)){throw 'unreachable wake'}
    'PASS. In-memory prerequisites only.'
    return
}
if((Get-ItemPropertyValue 'HKLM:\HARDWARE\DESCRIPTION\System\BIOS' SystemProductName) -ne 'Lenovo Legion Y700 Gen 4'){
    throw 'Not TB322FU AuxiliaryOS'
}
$machine=[Microsoft.Win32.Registry]::LocalMachine
$volatile='HARDWARE\Y700WakeW1'
$isPower=$Source -eq 'Power'
if($isPower){
    $ponVersion=(Get-ItemProperty -LiteralPath 'HKLM:\SYSTEM\CurrentControlSet\Services\Y7Pon\Parameters' -ErrorAction SilentlyContinue).WkVersion
    if($ponVersion -ge 0x0200){
        if($Step -ne 'Status' -or $Reserve){throw 'W2 does not use W1 tickets. Use the standalone W2 tools.'}
        $w2Reader=Join-Path $PSScriptRoot 'install-power\Read-Standby.ps1'
        if(Test-Path -LiteralPath $w2Reader){& $w2Reader}
        else{'W2 uses HARDWARE\Y700WakeW2. Use Read-Standby.ps1 for status.'}
        return
    }
}
$id=if($isPower){'ACPI\Y7WK0002\0'}else{'ACPI\Y7WK0001\0'}
$target=Get-PnpDevice -PresentOnly -InstanceId $id -ErrorAction SilentlyContinue
$old=$machine.OpenSubKey($volatile)
$ticket=0
$passed=0
if($old){
    try {
        $passed=[int]$old.GetValue($Source+'Passed',0)
        $ticket=[int]$old.GetValue($Source,0)
    }finally{$old.Dispose()}
}
[pscustomobject]@{Source=$Source;LabNodePresent=[bool]$target;LastPassed=$passed;Ticket=$ticket;Action=$Step}
if($Step -eq 'Status'){return}
if($Step -eq 'Cancel'){
    if($Reserve -and $PSCmdlet.ShouldProcess($Source,'Cancel volatile ticket and prior checks')){
        $reg=$machine.OpenSubKey($volatile,$true)
        if($reg){try{$reg.DeleteValue($Source,$false);$reg.DeleteValue($Source+'Passed',$false)}finally{$reg.Dispose()}}
    }
    return
}
if($ticket){throw 'Ticket already pending. Check the device before cancelling.'}
if(!$target){throw 'Matching ACPI resource not present. This script never creates one.'}
$cc='HKLM:\SYSTEM\CurrentControlSet'
function Get-WakeServiceFile([string]$Name){
    $file=(Get-Item -LiteralPath "$cc\Services\$Name").GetValue('ImagePath','',1) -replace '^\\SystemRoot','C:\Windows' -replace '^system32\\','C:\Windows\System32\'
    if(!(Test-Path -LiteralPath $file -PathType Leaf)){throw "Missing $Name"}
    return (Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash
}
$ready=$true
$busy=$false
if($isPower){
    $pon=Get-ItemProperty -LiteralPath "$cc\Services\Y7Pon\Parameters" -ErrorAction SilentlyContinue
    if($pon.WkVersion -in 0x0103,0x0104){
        if($Step -eq 'Wake'){throw 'The shared PON desktop build cannot wake Windows.'}
        if($Step -eq 'Desktop'){
            $desktopKeys=Get-ItemProperty -LiteralPath "$cc\Services\Y700Keys\Parameters"
            if($pon.WkVersion -ne 0x0104 -or $pon.WkMode -ne 1 -or $pon.WkInspectPassed -ne 1 -or
               $pon.WkApid -ne 581 -or $pon.WkApidMap -ne 0x01001300 -or $pon.WkOwner -ne 0 -or
               $pon.WkRouteMatch -ne 1 -or $pon.WkDirectGate -ne 0 -or $pon.WkGateOwned -ne 0 -or
               $desktopKeys.Mode -ne 2 -or $desktopKeys.Ready -ne 1 -or $desktopKeys.Stable -ne 0 -or
               $desktopKeys.Seen -ne 7 -or $desktopKeys.Result -ne 0 -or $desktopKeys.Failures -ne 0){
                throw 'Shared PON requires W1C inspection and released keys in volume-only mode.'
            }
        }
    }
    $spmi=Get-Service -Name qcspmi -ErrorAction Stop
    if($spmi.Status -ne 'Running' -or (Get-WakeServiceFile 'qcspmi') -ne '6BE70885631934312EFE7C0699B88F613F61D8F246DF6DB2C916AD1100C5505F'){throw 'Unexpected SPMI provider'}
    $native=Get-PnpDevice -PresentOnly -InstanceId 'ACPI\QCOMF112\1'
    if($native.Service -or [int]$native.ConfigManagerErrorCode -ne 28 -or (Get-Service qcpmgpio -ErrorAction SilentlyContinue)){
        throw 'PM01 must be unbound with no legacy PMIC GPIO service'
    }
    if($Step -eq 'Wake'){
        $keys=Get-Service -Name Y700Keys
        $guard=Get-ItemProperty -LiteralPath "$cc\Services\Y700Keys\Parameters"
        $file=Join-Path $PSScriptRoot 'Keys\Y700Keys.sys'
        $ready=$keys.Status -eq 'Running' -and $guard.WkGuardVersion -eq 0x57310001 -and
           $guard.Result -eq 0 -and $guard.Starting -eq 0 -and $guard.Stable -eq 0 -and
           (Get-WakeServiceFile 'Y700Keys') -eq (Get-FileHash -LiteralPath $file).Hash
    }
}else{
    $owners=@(Get-Service Y700Bt,PianoWcnBluetooth -ErrorAction SilentlyContinue|Where-Object {$_.Status -ne 'Stopped'})
    $legacy=Get-PnpDevice -PresentOnly -InstanceId 'ROOT\Y700BT\0000' -ErrorAction SilentlyContinue
    $busy=($owners.Count -gt 0) -or ($legacy -and [int]$legacy.ConfigManagerErrorCode -ne 22)
    if($Step -ne 'Inspect'){
        if(!(Test-Path -LiteralPath 'C:\Y700Bt\fw\gngbtfw20.tlv')){throw 'Existing board firmware missing'}
        if(Get-PnpDevice -PresentOnly -InstanceId 'ACPI\QCOMF18C\0' -ErrorAction SilentlyContinue){throw 'Native UART device present'}
    }
}
if(!(Test-WakePrerequisite $code[$Step] $passed ([bool]$target) $busy $ready)){
    throw 'Rejected. Check previous stage, duplicate owner and key guard.'
}
if(!$Reserve){'Dry run. No ticket issued.';return}
if($PSCmdlet.ShouldProcess($Source,"Reserve $Step for next device start in this boot")){
    $reg=$machine.CreateSubKey($volatile,[Microsoft.Win32.RegistryKeyPermissionCheck]::ReadWriteSubTree,[Microsoft.Win32.RegistryOptions]::Volatile)
    try{
        if($reg.GetValue($Source,0) -or $reg.GetValue($Source+'Passed',0) -ne $passed){throw 'State changed'}
        $reg.SetValue($Source,(0x57310000+$code[$Step]),[Microsoft.Win32.RegistryValueKind]::DWord)
    }finally{$reg.Dispose()}
    'One start reserved. No device was started or reloaded.'
}
