#Requires -RunAsAdministrator
[CmdletBinding()]
param([ValidateSet('Status','Off','Observe','Volume','Buttons','Keep')][string]$Mode='Status')
$ErrorActionPreference='Stop'
$ProgressPreference='SilentlyContinue'
$k='HKLM:\SYSTEM\CurrentControlSet\Services\Y700Keys\Parameters'
$gate="$k\Session"
if($env:PROCESSOR_ARCHITECTURE -ne 'ARM64' -or (Get-ItemPropertyValue 'HKLM:\HARDWARE\DESCRIPTION\System\BIOS' SystemProductName) -ne 'Lenovo Legion Y700 Gen 4'){throw 'Unsupported tablet'}
if($Mode -eq 'Off'){
    Set-ItemProperty $gate Mode 4 -Type DWord
    Set-ItemProperty $gate Confirmed 0 -Type DWord
    Set-ItemProperty $k Daily 0 -Type DWord
    Start-Sleep -Milliseconds 1600
}else{
    $r=Get-ItemProperty $k
    if($Mode -ne 'Status'){
        if($r.Version -ne 0x70010002 -or $r.Result -or $r.Starting){throw 'Check the driver and previous stop first'}
        $sp=Get-CimInstance Win32_SystemDriver -Filter "Name='qcspmi'"
        if($sp.State -ne 'Running' -or (Get-FileHash $sp.PathName).Hash -ne '6BE70885631934312EFE7C0699B88F613F61D8F246DF6DB2C916AD1100C5505F'){throw 'Unknown SPMI provider'}
        if((Get-PnpDevice -InstanceId 'ACPI\ACPI0011\0').Status -eq 'OK' -or
            (Get-PnpDevice -InstanceId 'ACPI\QCOMF112\1').Status -eq 'OK'){throw 'Native buttons or PMIC GPIO already present'}
        if($Mode -ne 'Observe' -and ($r.Seen -ne 7 -or !$r.Ready -or $r.Stable)){throw 'Observe all three press/release pairs and release buttons first'}
        if($Mode -in 'Buttons','Keep'){
            $bright=Get-PnpDevice -InstanceId 'ROOT\Y700BRIGHT\0000'
            if($bright.Status -ne 'OK' -or $bright.Service -ne 'Y700AuxBright'){throw 'Paired backlight driver required'}
            $version=(Get-PnpDeviceProperty -InstanceId $bright.InstanceId -KeyName DEVPKEY_Device_DriverVersion).Data
            if($version -eq '1.0.0.3'){
                # R3 retains the private SAFE/TOGGLE ABI. Accept only the tested image.
                $lamp=Get-CimInstance Win32_SystemDriver -Filter "Name='Y700AuxBright'"
                if($lamp.State -ne 'Running' -or
                   (Get-FileHash -LiteralPath $lamp.PathName).Hash -ne '7C62C81471ADA19975B1C6FA0FE959FBCC18DDCD0674E38E266C6F16EAD4C914'){
                    throw 'Unexpected R3 backlight driver'
                }
            }elseif($version -ne '1.0.0.2'){throw 'Paired backlight driver required'}
        }
        if($Mode -eq 'Keep'){
            if($r.Mode -ne 3 -or $r.Reports -lt 4 -or $r.Toggles -lt 2 -or $r.LampStatus -or $r.LastBlank){throw 'Check volume and backlight off/on first'}
            Set-ItemProperty $k Daily 0x70010002 -Type DWord
            Set-ItemProperty $gate Confirmed 0x70010002 -Type DWord
        }else{
            $requested=@{Observe=1;Volume=2;Buttons=3}[$Mode]
            Set-ItemProperty $gate Mode $requested -Type DWord
            Start-Sleep -Milliseconds 1800
        }
    }
}
$r=Get-ItemProperty $k
$r|Select-Object * -ExcludeProperty PS*|Format-List
if($r.Result){throw 'Check Step and Result'}
if($requested -and $r.Mode -ne $requested){throw 'Mode transition pending or refused'}
if($Mode -eq 'Off' -and $r.Mode){throw 'Check pending stop'}
if($Mode -ne 'Status'){"PASS $Mode"}
