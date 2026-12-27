#Requires -RunAsAdministrator
[CmdletBinding()]
param([ValidateSet('Status','Muted','Switch','CheckDSP','Enable','Off','Restore')][string]$Action='Status')
$ErrorActionPreference='Stop'
$ProgressPreference='SilentlyContinue'
# 0.1.1.5 + 0.3.1.0 triggered five ARM64 0x124/0x11 crashes in PCM teardown.
# Reject before writing any registry value, including EnablePlayback.
if($Action -in 'Switch','CheckDSP','Enable'){
    throw 'Playback quarantined after WHEA at Y700Wifi!Board::detach. Keep Y700Speaker disabled.'
}
$k='HKLM:\SYSTEM\CurrentControlSet\Services\Y700Speaker\Parameters'
$old='C:\Y700Audio\backup-0111'
$bios=Get-ItemProperty 'HKLM:\HARDWARE\DESCRIPTION\System\BIOS'
if(([BitConverter]::ToString([Security.Cryptography.SHA256]::Create().ComputeHash([Text.Encoding]::UTF8.GetBytes($env:COMPUTERNAME.ToUpperInvariant()))).Replace('-','')) -ne 'A2EBEA82EEC961C2C6F27853F4EE4D8C7B12945C1765CF979A5793F03A8DCBAD' -or $env:PROCESSOR_ARCHITECTURE -ne 'ARM64' -or $bios.SystemManufacturer -ne 'Lenovo' -or $bios.SystemProductName -ne 'Y700' -or $bios.SystemFamily -ne 'SM8750P'){throw 'This package is for the tested TB322FU only.'}
$expected=@{
    Speaker='DD9CDA28AA5631BD61938B04863E1E22D2608301BFAA63C9CDE4454F0C1055B9'
    Battery='18EBD385685BEA067F02114374DA03156096700FDBE9B0435F947476627AF87A'
    Wifi='8C49D3D16DF6AE67AC774FF89A4F3EA22F1496B28836A586CA6096DAA8EC3301'
}
$defaults=@{Battery='646B92D35DF83817B8CB57FED8067EB57A9149A88CB5368CBD6DE4514B3AE890';Wifi='B8B8FEC3DFA5C90FE6C3686F030719B36381185768AB87C4BAD47426AEA523D0'}
$ids=@{Battery='ROOT\Y700BATTERY\0000';Wifi='ACPI\YLEN7003\1';Speaker='ROOT\Y700AUDIO\0000'}
$versions=@{Battery='0.2.1.0';Wifi='0.3.1.0';Speaker='0.1.1.5'}
$original=@{Battery='0.2.0.2';Wifi='0.3.0.2'}
$cert='4BFC4C78E2CC7795CE2E314B664D3EDB8F7448A7'
$speakerCert='3228C8035965A2F16D282D5179F56E90137912B2'
$silentHash='7C12BCFD7CD7916FCF513D09A63B1538FF89CA9E5140745B8BB44755DD2FA98D'
$companions=if(Test-Path "$PSScriptRoot\Battery\Y700Battery.sys"){$PSScriptRoot}else{'C:\Y700Audio\stereo-0114'}
$selected=@{}
$boot=(Get-CimInstance Win32_OperatingSystem).LastBootUpTime
foreach($row in Get-CimInstance Win32_PnPSignedDriver){foreach($kind in $ids.Keys){if($row.DeviceID -eq $ids[$kind]){$selected[$kind]=$row}}}
function Show-StereoStatus {
    $selected.Values | Format-Table DeviceID,DriverVersion,InfName
    Get-PnpDevice -PresentOnly -Class 'AudioEndpoint','MEDIA','Battery' | Format-Table Status,Class,FriendlyName
    Get-CimInstance Win32_Battery | Format-Table EstimatedChargeRemaining,BatteryStatus
    Get-NetAdapter | Format-Table Status,Name,InterfaceDescription
    Get-ItemProperty $k | Select-Object -Property * -ExcludeProperty PS* | Format-List
    "Boot $boot"
}
function Set-StereoMode([int]$Value){New-ItemProperty -Path $k -Name EnablePlayback -Value $Value -PropertyType DWord -Force | Out-Null}
function Assert-StereoBinary([string]$File,[string]$Hash,[string]$Signer){
    if((Get-FileHash -LiteralPath $File).Hash -ne $Hash){throw "File mismatch: $File"}
    $sig=Get-AuthenticodeSignature -LiteralPath $File
    if($sig.Status -ne 'Valid' -or ($Signer -and $sig.SignerCertificate.Thumbprint -ne $Signer)){throw "Signature mismatch: $File"}
}
function Assert-StereoInstalled([string]$Kind){
    if($selected[$Kind].DriverVersion -ne $versions[$Kind]){throw "Wrong version for $Kind"}
    if((Get-PnpDevice -InstanceId $ids[$Kind]).Status -ne 'OK'){throw "PNP error: $Kind"}
}
if($Action -eq 'Status'){Show-StereoStatus;return}
if($Action -eq 'Off'){Set-StereoMode 0;return}
if($Action -in 'Switch','Restore'){
    foreach($kind in 'Battery','Wifi'){
        Assert-StereoBinary "$old\$kind\Y700$kind.sys" $defaults[$kind] ''
        if($selected[$kind].DriverVersion -notin $versions[$kind],$original[$kind]){throw "Check current driver: $kind"}
    }
    Set-StereoMode 0
    if($Action -eq 'Switch'){
        if($selected.Battery.DriverVersion -eq $versions.Battery -and $selected.Wifi.DriverVersion -eq $versions.Wifi){throw 'Companion drivers already selected. Check Status and boot marker.'}
        Assert-StereoInstalled 'Speaker'
        foreach($kind in 'Battery','Wifi'){
            Assert-StereoBinary "$companions\$kind\Y700$kind.sys" $expected[$kind] $cert
            if((Get-AuthenticodeSignature "$companions\$kind\Y700$kind.cat").SignerCertificate.Thumbprint -ne $cert){throw "Unexpected catalog: $kind"}
        }
        $source=$companions
        $boot.ToFileTimeUtc() | Set-Content -LiteralPath "$companions\switch-boot.txt" -Encoding Ascii
    }else{$source=$old}
    foreach($kind in 'Battery','Wifi'){
        if($Action -eq 'Restore'){
            if($selected[$kind].DriverVersion -eq $original[$kind]){continue}
            $inf=$selected[$kind].InfName
            if($inf -notmatch '^oem\d+\.inf$'){throw 'Invalid INF'}
            $entry=Get-WindowsDriver -Online -Driver $inf
            if((Split-Path $entry.OriginalFileName -Leaf) -ne "Y700$kind.inf"){throw 'Wrong provider INF'}
            Assert-StereoBinary (Join-Path (Split-Path $entry.OriginalFileName) "Y700$kind.sys") $expected[$kind] $cert
            pnputil.exe /delete-driver $inf /uninstall
            if($LASTEXITCODE -notin 0,3010){throw "Could not remove $inf"}
        }
        pnputil.exe /add-driver "$source\$kind\Y700$kind.inf" /install
        if($LASTEXITCODE -notin 0,3010){throw "Install failed: $kind"}
        if($kind -eq 'Battery'){New-ItemProperty -Path 'HKLM:\SYSTEM\CurrentControlSet\Services\Y700BatteryRoot\Parameters' -Name EnableMeter -Value 1 -PropertyType DWord -Force | Out-Null}
    }
    'Switch request submitted. Restart Windows before the DSP test. No reboot was triggered.'
    return
}
Assert-StereoInstalled 'Speaker'
Assert-StereoBinary "$PSScriptRoot\SilentCheck.exe" $silentHash $speakerCert
$svc=Get-CimInstance Win32_SystemDriver -Filter "Name='Y700Speaker'"
if($svc.State -ne 'Running'){throw 'Speaker service stopped'}
Assert-StereoBinary $svc.PathName $expected.Speaker $speakerCert
$before=Get-ItemProperty $k
if($before.Powered -or $before.WindowPinned){throw 'Audio path still active or DMA cleanup pending'}
if($Action -ne 'Muted'){
    foreach($kind in 'Wifi','Battery'){Assert-StereoInstalled $kind}
    $marker=[long](Get-Content -LiteralPath "$companions\switch-boot.txt" -Raw)
    if($boot.ToFileTimeUtc() -le $marker){throw 'A fresh boot is required for the GLINK handoff.'}
    if(!(Get-CimInstance Win32_Battery)){throw 'Meter not ready'}
    if($Action -eq 'Enable'){
        $verified=(Get-Content -LiteralPath "$PSScriptRoot\verified-dsp.txt" -Raw).Trim()
        if($verified -ne "$($boot.ToFileTimeUtc())/$($before.Session)"){throw 'Run CheckDSP in this boot first'}
        if($before.Result -ne 0 -or $before.Errors -ne 0 -or $before.Late -ne 0 -or $before.WindowPinned -ne 0 -or $before.PeriodsDone -lt 60 -or $before.PeriodsSent -ne $before.PeriodsDone -or $before.UndosFailed -ne 0 -or $before.Powered -ne 0){throw 'Run CheckDSP successfully before enabling playback'}
        Set-StereoMode 1;return
    }
}
try{
    if($Action -eq 'Muted'){
        New-ItemProperty -Path $k -Name BenchPackets -Value 0 -PropertyType DWord -Force | Out-Null
        Set-StereoMode 2
    }else{Set-StereoMode 1}
    # Clear a cached failed stream only after the test mode is active.
    # Do not stop other endpoints or any dependent services.
    if(@((Get-Service Audiosrv).DependentServices | Where-Object Status -eq 'Running').Count -eq 0 -and
       @(Get-PnpDevice -PresentOnly -Class AudioEndpoint).Count -eq 1){
        Restart-Service -Name Audiosrv
        Start-Sleep -Seconds 2
    }
    & "$PSScriptRoot\SilentCheck.exe"
    $rc=$LASTEXITCODE
}finally{Set-StereoMode 0}
Start-Sleep -Seconds 4
Show-StereoStatus
if($rc){throw "WASAPI code $rc"}
$r=Get-ItemProperty $k
if($r.Chip34 -ne 0x2308 -or $r.Chip37 -ne 0x2308 -or $r.Fmt34 -ne 0x24e8 -or $r.Fmt37 -ne 0x28e8 -or $r.BoardError -ne 0 -or $r.Powered -ne 0){throw 'Check amplifier status'}
if($Action -eq 'Muted'){
    if($r.ResourceStep -ne 755 -or $r.BenchPackets -lt 60 -or ($r.Ctl34 -band 0x8103) -ne 0x8103 -or ($r.Ctl37 -band 0x8103) -ne 0x8103){throw 'Muted test incomplete'}
    'PASS Windows render and muted amplifier readback only. DSP and audible playback were not tested.'
}else{
    if($before.Session -eq $r.Session -or $r.ResourceStep -ne 860 -or $r.Result -ne 0 -or $r.Errors -ne 0 -or $r.Late -ne 0 -or $r.UndosFailed -ne 0 -or $r.WindowPinned -ne 0 -or $r.PeriodsDone -lt 60 -or $r.PeriodsSent -ne $r.PeriodsDone -or ($r.Sys34 -band 0x211) -ne 0x211 -or ($r.Sys37 -band 0x211) -ne 0x211){throw 'Check graph, DSP and DMA counters'}
    "$($boot.ToFileTimeUtc())/$($r.Session)" | Set-Content -Encoding Ascii -LiteralPath "$PSScriptRoot\verified-dsp.txt"
    'PASS silent hardware path. Verify audible left and right output separately.'
}
