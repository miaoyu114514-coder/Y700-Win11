#Requires -RunAsAdministrator
[CmdletBinding()]
param([ValidateSet('Status','Off','Muted','Link','Clock','Query','Map','Pcm','Left','Right','Enable','Keep','Reset')][string]$Action='Status')
$ErrorActionPreference='Stop'
$ProgressPreference='SilentlyContinue'
$k='HKLM:\SYSTEM\CurrentControlSet\Services\Y700AuxSpeaker\Parameters'
$gate="$k\SessionV2"
$bios=Get-ItemProperty 'HKLM:\HARDWARE\DESCRIPTION\System\BIOS'
if(([BitConverter]::ToString([Security.Cryptography.SHA256]::Create().ComputeHash([Text.Encoding]::UTF8.GetBytes($env:COMPUTERNAME.ToUpperInvariant()))).Replace('-','')) -ne 'A2EBEA82EEC961C2C6F27853F4EE4D8C7B12945C1765CF979A5793F03A8DCBAD' -or $env:PROCESSOR_ARCHITECTURE -ne 'ARM64' -or
    $bios.SystemManufacturer -ne 'Lenovo' -or $bios.SystemProductName -ne 'Lenovo Legion Y700 Gen 4'){throw 'Not the verified AuxOS device'}
function Clear-AuxPermit {
    if(Test-Path $gate){Set-ItemProperty -LiteralPath $gate -Name Permit -Value ([byte[]]::new(24)) -Type Binary}
}
function Show-AuxState {
    Get-PnpDevice -PresentOnly | Where-Object {$_.Class -in 'AudioEndpoint','MEDIA','Battery' -or $_.Service -in 'qcGLINK','qcadcm'} |
        Format-Table Status,Problem,Service,FriendlyName | Out-String -Width 160
    if(Test-Path $k){Get-ItemProperty $k | Select-Object -Property * -ExcludeProperty PS* | Format-List}
}
function Assert-AuxFile($File,$Hash,$Signer){
    if((Get-FileHash -LiteralPath $File).Hash -ne $Hash){throw "Wrong binary $File"}
    $s=Get-AuthenticodeSignature -LiteralPath $File
    if($s.Status -ne 'Valid' -or $s.SignerCertificate.Thumbprint -ne $Signer){throw "Wrong signature $File"}
}
if($Action -eq 'Off'){
    Clear-AuxPermit
    Set-ItemProperty $gate DesktopEpoch 0 -Type QWord
    Set-ItemProperty $k DesktopBuild 0 -Type DWord
    'Playback disabled for new streams. Stop any active apps to drain the current stream.'
    return
}
if($Action -eq 'Status'){Show-AuxState;return}
$m=Get-Content -Raw -LiteralPath "$PSScriptRoot\speaker-manifest.json" | ConvertFrom-Json
$svc=Get-CimInstance Win32_SystemDriver -Filter "Name='Y700AuxSpeaker'"
$dev=Get-PnpDevice -InstanceId 'ROOT\Y700AUDIO\0000'
if($dev.Status -ne 'OK' -or $dev.Service -ne $svc.Name -or $svc.State -ne 'Running'){throw 'Aux speaker not active'}
Assert-AuxFile $svc.PathName $m.speaker $m.signer
Assert-AuxFile "$PSScriptRoot\SilentCheck.exe" $m.silent $m.signer
$g=Get-CimInstance Win32_SystemDriver -Filter "Name='qcGLINK'"
if($g.State -ne 'Running' -or (Get-FileHash $g.PathName).Hash -ne '560EC45812EE83D8D65E89C1421EBBDFEE070FB93D0D983F9DB027209162ECB6'){throw 'Unexpected GLINK driver'}
if((Get-PnpDevice -InstanceId 'ACPI\QCOMF10E\0').Status -ne 'OK'){throw 'ADSP unavailable'}
# PMIC may be reconnecting independently of the adsp_apps channel.
if(!(Get-CimInstance Win32_Battery)){
    Add-Type -AssemblyName System.Windows.Forms
    if([Windows.Forms.SystemInformation]::PowerStatus.PowerLineStatus -ne 'Online'){throw 'No meter or external power'}
    Write-Warning 'PMIC telemetry absent. OS reports external power. Checking audio separately.'
}
if(@(Get-CimInstance Win32_SystemDriver | Where-Object {$_.State -eq 'Running' -and $_.Name -in 'qcadcm','qcasd','qcaucd','Y700Speaker','Y700BatteryRoot','Y700WifiNdis'}).Count){throw 'Another audio or shared memory provider is running'}
$sm=Get-CimInstance Win32_SystemDriver -Filter "Name='qcsmmu'"
if($sm.State -ne 'Running' -or (Get-FileHash $sm.PathName).Hash -ne '1A02D233A42372431C0E3C7473C7B60ACF748580BA0473ABFD04DE78C109B694'){throw 'Unknown SMMU binary'}
$device='ACPI\QCOMF114\0'
if((Get-PnpDevice -InstanceId $device).Status -ne 'OK'){throw 'Apps SMMU unavailable'}
$driver=Get-ItemPropertyValue "HKLM:\SYSTEM\CurrentControlSet\Enum\$device" Driver
$client="HKLM:\SYSTEM\CurrentControlSet\Control\Class\$driver\0\S2CB\0x07"
if(@(Get-ChildItem $client -Recurse).Count -ne 2 -or
    [BitConverter]::ToString([byte[]](Get-ItemPropertyValue "$client\0x04\0x36" MAP)) -ne 'FF-10-01-00-80-FF-10-41-00-20'){throw 'Unexpected client 7 route'}
$ep=@(Get-PnpDevice -PresentOnly -Class AudioEndpoint)
if($ep.Count -ne 1 -or $ep[0].Status -ne 'OK' -or $ep[0].FriendlyName -notmatch 'Y700 TB322FU AW88461' -or
   @((Get-Service Audiosrv).DependentServices | Where-Object Status -eq 'Running').Count){throw 'Check endpoint and service usage first'}
$epoch=Get-ItemPropertyValue $gate Epoch
$b=Get-ItemProperty $k
if(!$epoch -or $b.GateStatus -ne 0 -or $b.Quarantined -or $b.Powered){throw 'Not ready or quarantined'}
if($Action -eq 'Reset'){
    if($b.PlaybackVersion -ne 0x1041 -or $b.Session -or $b.LastMode -or $b.WindowPinned -or
       !$b.DesktopBusy -or $b.ResourceStep -ne 720){throw 'Reset is only available on a fresh idle device after an interrupted session'}
    Clear-AuxPermit
    Set-ItemProperty $gate DesktopEpoch 0 -Type QWord
    Set-ItemProperty $k DesktopBuild 0 -Type DWord
    Set-ItemProperty $k DesktopBusy 0 -Type DWord
    'Interlock cleared. Playback stays off until revalidated.'
    return
}
if($b.PlaybackVersion -ne 0x1041 -or $b.WindowPinned -or $b.DesktopBusy){throw 'Check playback build or outstanding DMA'}
if(Get-Process pnputil,devcon,SilentCheck -ErrorAction SilentlyContinue){throw 'Concurrent driver operation'}
if($Action -eq 'Enable' -or $Action -eq 'Keep'){
    if($b.SilentChecks -lt 2 -or $b.Result -or !$b.UnmapAck -or !$b.VcmClosed -or !$b.WindowIdle -or
       !$b.ChannelClosed -or $b.InFlight -or $b.MuteLeaks -or (Get-ItemPropertyValue $gate PcmOK) -ne $epoch){
        throw 'Need two clean PCM checks on this boot'
    }
    Clear-AuxPermit
    if($Action -eq 'Keep'){
        if($b.DesktopClean -lt 3 -or $b.Stage -ne 8 -or $b.DesktopBuild -or $b.Errors -or $b.Late -or $b.ProviderMask -ne 3){throw 'Run Windows playback validation before Keep'}
        Set-ItemProperty $k DesktopBuild 0x1041 -Type DWord
        Set-ItemProperty $gate DesktopEpoch 0 -Type QWord
    }else{
        Set-ItemProperty $k DesktopBuild 0 -Type DWord
        Set-ItemProperty $k DesktopBusy 0 -Type DWord
        Set-ItemProperty $gate DesktopEpoch $epoch -Type QWord
    }
    "PASS $Action (desktop playback)"
    return
}
if($b.DesktopBuild -eq 0x1041 -or (Get-ItemProperty $gate).DesktopEpoch -eq $epoch){throw 'Use Off before diagnostic checks'}
$stage=@{Muted=0;Link=1;Clock=2;Query=3;Map=4;Pcm=5;Left=6;Right=7}[$Action]
if($stage -ge 2){
    if((Get-ItemPropertyValue $gate LinkOK) -ne $epoch -or (Get-ItemPropertyValue $gate MutedOK) -ne $epoch){
        throw 'Both previous checks must pass on this boot'
    }
}
foreach($prior in @('Clock','Query','Map','Pcm')){
    $index=@{Clock=2;Query=3;Map=4;Pcm=5}[$prior]
    if($stage -gt $index -and (Get-ItemPropertyValue $gate ($prior+'OK')) -ne $epoch){throw "Missing $prior check"}
}
if($stage -ge 6 -and ($b.SilentChecks -lt 2 -or $b.Result -or !$b.UnmapAck -or !$b.VcmClosed -or !$b.WindowIdle)){throw 'Need two clean PCM checks'}
if(-not ('AuxClock'  -as [type])){
    Add-Type -TypeDefinition 'public static class AuxClock { [System.Runtime.InteropServices.DllImport("kernel32.dll")] public static extern ulong GetTickCount64(); }'
}
Clear-AuxPermit
New-ItemProperty -LiteralPath $gate -Name CheckStage -Value $stage -PropertyType DWord -Force | Out-Null
New-ItemProperty -LiteralPath $gate -Name ($Action+'OK') -Value 0 -PropertyType QWord -Force | Out-Null
$mode=if($stage -eq 0){2}elseif($stage -ge 6){$stage}else{1}
try{
    $until=[uint64]([AuxClock]::GetTickCount64()+13000)
    [byte[]]$grant=[BitConverter]::GetBytes([uint64]$epoch)+[BitConverter]::GetBytes($until)+[BitConverter]::GetBytes([uint64]$mode)
    Set-ItemProperty -LiteralPath $gate -Name Permit -Value $grant -Type Binary
    Restart-Service Audiosrv
    Start-Sleep -Seconds 2
    if($stage -eq 6){& "$PSScriptRoot\SilentCheck.exe" /left}
    elseif($stage -eq 7){& "$PSScriptRoot\SilentCheck.exe" /right}
    else{& "$PSScriptRoot\SilentCheck.exe"}
    $rc=$LASTEXITCODE
}finally{Clear-AuxPermit}
# Some shared-mode clients retain the engine for ~20 s after Stop.
# Wait for the matching Pause snapshot, not just for the WASAPI process.
$wait=[Diagnostics.Stopwatch]::StartNew()
do{
    Start-Sleep -Milliseconds 250
    $pending=Get-ItemProperty $k
    if($pending.Quarantined -or $pending.WindowPinned -or $rc -ne 0){break}
    if($pending.Session -ne $b.Session -and $pending.Stage -eq $stage -and $pending.BenchPackets -gt 0){break}
}while($wait.ElapsedMilliseconds -lt 32500)
Show-AuxState
$r=Get-ItemProperty $k
function Assert-AuxResult($rc,$r,$stage,$mode,$b,$epoch,$readEpoch){
$required='Stage','Session','Result','LastMode','Quarantined','Powered','BenchPackets'
if($stage -notin 1,3,4){$required+='BoardError','Chip34','Chip37','Fmt34','Fmt37','Ctl34','Ctl37'}
if($stage -in 1,2,5,6,7){$required+='SpfReady','ChannelClosed','RouterFault','CloseRc','GlinkRc','PacketsRx','PacketsTx'}
if($stage -ge 3){$required+='VcmVersion','VcmSize','VcmMagic','VcmCount','VcmBank','VcmKind','VcmError','VcmClosed','WindowIdle','WindowPinned'}
if($stage -ge 4){$required+='VcmIova','VcmUnback'}
if($stage -ge 5){$required+='PeriodsSent','PeriodsDone','InFlight','Errors','Late','UnmapAck','LeftPeak','RightPeak','SilentChecks'}
if($stage -eq 2 -or $stage -ge 5){$required+='GraphState','GraphError','GraphTimeouts','UndosFailed','GraphAnswers','ClockLocked','Sys34','Sys37'}
foreach($field in $required){if($null -eq $r.$field){throw "Missing field $field"}}
if($r.Session -eq 0 -or $rc -ne 0 -or $r.Stage -ne $stage -or $r.Result -ne 0 -or $r.LastMode -ne $mode -or
    ($b.LastMode -and $b.Session -eq $r.Session) -or $r.Quarantined -or $r.Powered -or
    $r.BenchPackets -lt 60 -or $epoch -ne $readEpoch){throw "WASAPI $rc or test incomplete"}
if($stage -notin 1,3,4 -and ($r.BoardError -or $r.Chip34 -ne 0x2308 -or $r.Chip37 -ne 0x2308 -or
    $r.Fmt34 -ne 0x24e8 -or $r.Fmt37 -ne 0x28e8 -or ($r.Ctl34 -band 0x8103) -ne 0x8103 -or ($r.Ctl37 -band 0x8103) -ne 0x8103)){throw 'Check amplifier readback'}
if($stage -in 1,2,5,6,7 -and ($r.SpfReady -ne 1 -or $r.ChannelClosed -ne 1 -or $r.RouterFault -or $r.CloseRc -or $r.GlinkRc -or $r.PacketsRx -lt 1 -or $r.PacketsTx -lt 1)){throw 'GLINK did not complete'}
if($stage -ge 3 -and ($r.VcmVersion -ne 2 -or $r.VcmSize -ne 416 -or $r.VcmMagic -ne 0x49554d4d -or
    $r.VcmCount -ne 1 -or $r.VcmBank -ne 54 -or $r.VcmKind -ne 4 -or $r.VcmError -or $r.VcmClosed -ne 1 -or
    $r.WindowPinned -or $r.WindowIdle -ne 1)){throw 'Native VCM unavailable or retained'}
if($stage -ge 4 -and ($r.VcmIova -lt 0x1000000 -or $r.VcmIova -gt 0x1ff0000 -or ($r.VcmIova -band 4095) -or $r.VcmUnback -ne 1)){throw 'Incomplete VCM mapping'}
if($stage -ge 5){
    $need=if($stage -eq 5){17}else{529}
    if($r.PeriodsDone -lt 100 -or $r.PeriodsDone -gt 240 -or $r.PeriodsSent -ne $r.PeriodsDone -or
       $r.InFlight -or $r.Errors -or $r.Late -or $r.UnmapAck -ne 1 -or $r.SilentChecks -lt 1 -or
       $r.PacketsTx -lt (21+$r.PeriodsSent) -or $r.PacketsRx -lt (21+$r.PeriodsDone) -or
       $r.GraphState -ne 4 -or $r.GraphError -or $r.GraphTimeouts -or $r.UndosFailed -or $r.GraphAnswers -ne 20 -or
       $r.ClockLocked -ne 1 -or ($r.Sys34 -band $need) -ne $need -or ($r.Sys37 -band $need) -ne $need){throw 'PCM transport or drain failed'}
    if(($stage -ne 6 -and $r.LeftPeak) -or ($stage -ne 7 -and $r.RightPeak) -or
       $r.LeftPeak -gt 1280 -or $r.RightPeak -gt 1280 -or ($stage -ge 6 -and
       ($r.SilentChecks -lt 2 -or ($r.LeftPeak+$r.RightPeak) -lt 1))){throw 'Unexpected channel or amplitude'}
}
if($stage -eq 2 -and ($r.PacketsTx -lt 19 -or $r.PacketsRx -lt 19 -or $r.GraphState -ne 4 -or $r.GraphError -or $r.GraphTimeouts -or $r.UndosFailed -or $r.GraphAnswers -ne 18 -or
    $r.ClockLocked -ne 1 -or ($r.Sys34 -band 17) -ne 17 -or ($r.Sys37 -band 17) -ne 17)){throw 'Clock graph did not close cleanly'}
}
Assert-AuxResult $rc $r $stage $mode $b $epoch (Get-ItemPropertyValue $gate Epoch)
Set-ItemProperty -LiteralPath $gate -Name ($Action+'OK') -Value ([long]$epoch) -Type QWord
"PASS $Action (stage $stage, session $($r.Session))"
