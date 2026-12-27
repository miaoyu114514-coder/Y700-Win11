#Requires -RunAsAdministrator
# TB322FU 0116 only. No installation, device enable, scheduled task or reboot.
[CmdletBinding()]
param([ValidateSet('Status','Off','Muted','CheckDSP','Enable')][string]$Action='Status')
$ErrorActionPreference='Stop'
$ProgressPreference='SilentlyContinue'
$k='HKLM:\SYSTEM\CurrentControlSet\Services\Y700Speaker\Parameters'
$gate="$k\SessionV2"
$bios=Get-ItemProperty 'HKLM:\HARDWARE\DESCRIPTION\System\BIOS'
if(([BitConverter]::ToString([Security.Cryptography.SHA256]::Create().ComputeHash([Text.Encoding]::UTF8.GetBytes($env:COMPUTERNAME.ToUpperInvariant()))).Replace('-','')) -ne 'A2EBEA82EEC961C2C6F27853F4EE4D8C7B12945C1765CF979A5793F03A8DCBAD' -or $env:PROCESSOR_ARCHITECTURE -ne 'ARM64' -or
   $bios.SystemManufacturer -ne 'Lenovo' -or $bios.SystemProductName -ne 'Y700' -or $bios.SystemFamily -ne 'SM8750P'){
    throw 'Wrong machine for this TB322FU package'
}
function Clear-StereoPermit {
    # Never create a key here. Its lifetime belongs to the driver.
    if(Test-Path -LiteralPath $gate){
        Set-ItemProperty -LiteralPath $gate -Name Permit -Value ([byte[]]::new(24)) -Type Binary
    }
}
function New-StereoPermit([UInt64]$Epoch,[UInt64]$Until,[UInt64]$Mode){
    [byte[]]$buf=[BitConverter]::GetBytes($Epoch)+[BitConverter]::GetBytes($Until)+[BitConverter]::GetBytes($Mode)
    return ,$buf
}
function Grant-StereoPermit([UInt64]$Mode){
    if($epoch -ne (Get-ItemPropertyValue $gate Epoch)){throw 'Hardware restarted'}
    if(-not ('StereoV2Clock' -as [type])){
        Add-Type -TypeDefinition 'public static class StereoV2Clock { [System.Runtime.InteropServices.DllImport("kernel32.dll")] public static extern ulong GetTickCount64(); }'
    }
    $ttl=if($Mode -eq 3){119000}else{14000}
    $buf=New-StereoPermit $epoch ([StereoV2Clock]::GetTickCount64()+$ttl) $Mode
    Set-ItemProperty -LiteralPath $gate -Name Permit -Value $buf -Type Binary
}
function Test-StereoResult($r){
    return ($r.ResourceStep -eq 860 -and $r.Result -eq 0 -and $r.LastMode -eq 1 -and
        $r.UnmapAck -eq 1 -and $r.WindowIdle -eq 1 -and $r.WindowPinned -eq 0 -and
        $r.GraphTimeouts -eq 0 -and $r.UndosFailed -eq 0 -and $r.SmmuFault -eq 0 -and
        $r.Errors -eq 0 -and $r.Late -eq 0 -and $r.PeriodsDone -ge 60 -and $r.PeriodsDone -eq $r.PeriodsSent -and
        $r.Chip34 -eq 0x2308 -and $r.Chip37 -eq 0x2308 -and $r.BoardError -eq 0 -and $r.Powered -eq 0 -and
        $r.Fmt34 -eq 0x24e8 -and $r.Fmt37 -eq 0x28e8 -and
        ($r.Sys34 -band 0x211) -eq 0x211 -and ($r.Sys37 -band 0x211) -eq 0x211)
}
function Assert-StereoFile($File,$Hash,$Signer){
    if((Get-FileHash -LiteralPath $File).Hash -ne $Hash){throw "Wrong binary $File"}
    $s=Get-AuthenticodeSignature -LiteralPath $File
    if($s.Status -ne 'Valid' -or $s.SignerCertificate.Thumbprint -ne $Signer){throw "Wrong signature $File"}
}
if($Action -eq 'Off'){Clear-StereoPermit;return}
$selected=Get-CimInstance Win32_PnPSignedDriver | Where-Object DeviceID -in 'ROOT\Y700AUDIO\0000','ACPI\YLEN7003\1','ROOT\Y700BATTERY\0000'
if($Action -eq 'Status'){
    $selected | Format-Table DeviceID,DriverVersion,InfName
    Get-CimInstance Win32_SystemDriver | Where-Object Name -in 'Y700Speaker','Y700WifiNdis','Y700BatteryRoot' | Format-Table Name,State,StartMode
    Get-ItemProperty $k | Select-Object -Property * -ExcludeProperty PS* | Format-List
    if(Test-Path $gate){Get-ItemProperty $gate | Format-List Epoch,Permit}
    return
}
$manifest=Get-Content -Raw -LiteralPath "$PSScriptRoot\pair.json" | ConvertFrom-Json
foreach($target in @(
    @{id='ROOT\Y700AUDIO\0000';svc='Y700Speaker';ver='0.1.1.6';hash=$manifest.speaker;sig=$manifest.signer},
    @{id='ACPI\YLEN7003\1';svc='Y700WifiNdis';ver='0.3.1.1';hash=$manifest.wifi;sig=$manifest.signer},
    @{id='ROOT\Y700BATTERY\0000';svc='Y700BatteryRoot';ver='0.2.1.0';hash='18EBD385685BEA067F02114374DA03156096700FDBE9B0435F947476627AF87A';sig='4BFC4C78E2CC7795CE2E314B664D3EDB8F7448A7'}
)){
    $row=@($selected | Where-Object DeviceID -eq $target.id)
    $svc=Get-CimInstance Win32_SystemDriver -Filter "Name='$($target.svc)'"
    if($row.Count -ne 1 -or $row[0].DriverVersion -ne $target.ver -or $svc.State -ne 'Running' -or
       (Get-PnpDevice -InstanceId $target.id).Status -ne 'OK'){throw "Wrong or inactive driver $($target.svc)"}
    Assert-StereoFile $svc.PathName $target.hash $target.sig
}
Assert-StereoFile "$PSScriptRoot\SilentCheck.exe" $manifest.silent $manifest.signer
$epoch=Get-ItemPropertyValue $gate Epoch
$before=Get-ItemProperty $k
if(!$epoch -or $before.GateStatus -ne 0 -or $before.WindowPinned -ne 0 -or $before.Powered -ne 0 -or
    $before.EnablePlayback -ne 0 -or !(Get-CimInstance Win32_Battery)){throw 'Gate not ready or path quarantined'}
if($Action -eq 'Enable'){
    if(!(Test-StereoResult $before) -or $before.SilentChecks -ne 2 -or $before.WindowReuses -lt 1 -or
        (Get-ItemPropertyValue $gate Verified) -ne "$epoch/$($before.Session)"){throw 'Two clean silent runs including reuse required'}
    Grant-StereoPermit 3
    'New playback streams permitted for 119 seconds. Use low volume. Off blocks new streams.'
    return
}
if(@((Get-Service Audiosrv).DependentServices | Where-Object Status -eq 'Running').Count -ne 0 -or
   @(Get-PnpDevice -PresentOnly -Class AudioEndpoint).Count -ne 1){throw 'Another audio endpoint or service is active'}
New-ItemProperty -LiteralPath $gate -Name Verified -PropertyType String -Value 'none' -Force | Out-Null
try{
    if($Action -eq 'Muted'){
        New-ItemProperty -Path $k -Name BenchPackets -Value 0 -PropertyType DWord -Force | Out-Null
        Grant-StereoPermit 2
    }else{Grant-StereoPermit 1}
    Restart-Service -Name Audiosrv
    Start-Sleep -Seconds 2
    & "$PSScriptRoot\SilentCheck.exe"
    $rc=$LASTEXITCODE
}finally{Clear-StereoPermit}
Start-Sleep -Seconds 4
$r=Get-ItemProperty $k
$r | Select-Object -Property * -ExcludeProperty PS* | Format-List
if($rc -ne 0 -or $epoch -ne (Get-ItemPropertyValue $gate Epoch)){throw "WASAPI failed or device restarted, code $rc"}
if($Action -eq 'Muted'){
    if($r.ResourceStep -ne 755 -or $r.BenchPackets -lt 60 -or $r.Powered -ne 0 -or
       $r.BoardError -ne 0 -or ($r.Ctl34 -band 0x8103) -ne 0x8103 -or ($r.Ctl37 -band 0x8103) -ne 0x8103){throw 'Muted bench failed'}
    'PASS muted bench only'
    return
}
if(!(Test-StereoResult $r) -or ($before.LastMode -ne 0 -and $r.Session -eq $before.Session)){throw 'Check DSP/DMA status before another attempt'}
Set-ItemProperty -LiteralPath $gate -Name Verified -Value "$epoch/$($r.Session)"
"PASS silent DSP path, checks=$($r.SilentChecks) reuses=$($r.WindowReuses)"
