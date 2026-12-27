#Requires -RunAsAdministrator
[CmdletBinding()]
param([ValidateSet('Status','Mute','Levels','Sustain','Cycles')][string]$Action='Status',
      [ValidateRange(1,30)][int]$Count=10,[ValidateRange(30,300)][int]$Seconds=65)
$ErrorActionPreference='Stop'
$ProgressPreference='SilentlyContinue'
$k='HKLM:\SYSTEM\CurrentControlSet\Services\Y700AuxSpeaker\Parameters'
$gate="$k\SessionV2"
$m=Get-Content -Raw "$PSScriptRoot\speaker-manifest.json"|ConvertFrom-Json
$svc=Get-CimInstance Win32_SystemDriver -Filter "Name='Y700AuxSpeaker'"
$ep=@(Get-PnpDevice -PresentOnly -Class AudioEndpoint)
if(([BitConverter]::ToString([Security.Cryptography.SHA256]::Create().ComputeHash([Text.Encoding]::UTF8.GetBytes($env:COMPUTERNAME.ToUpperInvariant()))).Replace('-','')) -ne 'A2EBEA82EEC961C2C6F27853F4EE4D8C7B12945C1765CF979A5793F03A8DCBAD' -or $svc.State -ne 'Running' -or
    (Get-FileHash $svc.PathName).Hash -ne $m.speaker -or $ep.Count -ne 1 -or
    $ep[0].Status -ne 'OK' -or $ep[0].FriendlyName -notmatch 'Y700 TB322FU AW88461'){throw 'Check the active driver and endpoint'}
if(-not ('Y700.Endpoint' -as [type])){Add-Type -Path "$PSScriptRoot\Endpoint.cs"}
$volume=New-Object Y700.Endpoint($ep[0].InstanceId)
"Initial "+$volume.Status()
if($Action -eq 'Status'){return}
$epoch=Get-ItemPropertyValue $gate Epoch
function Assert-Idle {
    $r=Get-ItemProperty $k
    if((Get-ItemPropertyValue $gate Epoch) -ne $epoch -or
       (($r.DesktopBuild -ne 0x1041) -and (Get-ItemProperty $gate).DesktopEpoch -ne $epoch) -or
       (Get-ItemPropertyValue $gate Permit) -ne 0 -or $r.WindowPinned -or $r.Powered -or $r.DesktopBusy -or
       $r.Quarantined -or $r.Result -or $r.InFlight -or (Get-Process pnputil,devcon,SilentCheck -ErrorAction SilentlyContinue)){
        throw 'Requires idle Windows playback with diagnostic permit cleared'
    }
    return $r
}
function Set-Low([int]$db,[bool]$mute){
    $volume.Low($db,$mute)
    "$(Get-Date -Format HH:mm:ss) "+$volume.Status()
}
function Wait-Drain($old,[int]$minimum,[int]$mode) {
    $sw=[Diagnostics.Stopwatch]::StartNew()
    do {
        Start-Sleep -Milliseconds 200
        $r=Get-ItemProperty $k
        if($r.Quarantined -or $r.WindowPinned -or $r.MuteLeaks){throw 'Stream fault. Do not retry'}
        if($r.DesktopClean -gt $old.DesktopClean -and !$r.DesktopBusy){break}
    }while($sw.ElapsedMilliseconds -lt 8500)
    $r=Assert-Idle
    $r | Select-Object Session,DesktopClean,PeriodsSent,PeriodsDone,SignalPeriods,MutedPeriods,MutedSignal,MuteLeaks,GainChanges,MinGain,MaxGain,SoftPeak,LoudPeak,LeftPeak,RightPeak,InFlight,Errors,Late,UnmapAck,VcmClosed,VcmUnback,ProviderMask,Powered,Quarantined,WindowPinned,GraphAnswers,ChannelClosed,PacketsTx,PacketsRx,Sys34,Sys37 | ConvertTo-Json -Compress
    if($r.DesktopClean -ne ($old.DesktopClean+1) -or $r.Stage -ne 8 -or $r.Session -eq $old.Session -or
        $r.PeriodsSent -ne $r.PeriodsDone -or $r.PeriodsDone -lt $minimum -or $r.ProviderMask -ne 3 -or
        !$r.UnmapAck -or !$r.VcmClosed -or !$r.VcmUnback -or !$r.ChannelClosed -or !$r.WindowIdle -or
        $r.GraphAnswers -ne 20 -or $r.GraphState -ne 4 -or $r.GraphError -or $r.GraphTimeouts -or $r.UndosFailed -or
        $r.PacketsTx -lt (21+$r.PeriodsDone) -or $r.PacketsRx -lt (21+$r.PeriodsDone) -or
        $r.BoardError -or $r.RouterFault -or $r.Errors -or $r.Late -or $r.MuteLeaks -or
        ($r.Sys34 -band 529) -ne 529 -or ($r.Sys37 -band 529) -ne 529){throw 'Desktop PCM verification failed'}
    if($mode -eq 0){
        if($r.LeftPeak -or $r.RightPeak -or $r.MutedPeriods -lt 40 -or $r.SignalPeriods){throw 'Mute failed'}
    }else{
        if(!$r.LeftPeak -or !$r.RightPeak -or $r.LeftPeak -gt 520 -or $r.RightPeak -gt 520 -or
           $r.SignalPeriods -lt 12){throw 'Check stereo amplitudes'}
    }
    if($mode -eq 2 -and ($r.MutedPeriods -lt 80 -or $r.GainChanges -lt 3 -or $r.MaxGain -le $r.MinGain -or
        !$r.SoftPeak -or $r.LoudPeak -lt 2*$r.SoftPeak)){throw 'Check gain and mute response'}
}
$null=Assert-Idle
$ms=if($Action -eq 'Cycles'){480}else{2000}
$data=[Y700.Endpoint]::Noise($ms)
$player=New-Object System.Media.SoundPlayer
$player.Stream=$data
$player.Load()
try{
    Set-Low -30 $true
    if($Action -eq 'Cycles'){
        Set-Low -26 $false
        for($i=1;$i -le $Count;$i++){
            $before=Assert-Idle
            $player.PlaySync()
            Wait-Drain $before 42 1
            "Cycle $i/$Count clean"
            Start-Sleep -Milliseconds 250
        }
    }else{
        $before=Assert-Idle
        if($Action -ne 'Mute'){Set-Low -30 $false}
        $player.PlayLooping()
        Start-Sleep -Milliseconds 1800
        $now=Get-ItemProperty $k
        if(!$now.DesktopBusy -or $now.Stage -ne 8 -or $now.Session -eq $before.Session -or $now.Quarantined){throw 'No active desktop stream'}
        if($Action -eq 'Mute'){
            $player.Stop()
            Wait-Drain $before 120 0
        }else{
            Set-Low -19 $false
            Start-Sleep -Seconds 2
            Set-Low -19 $true
            Start-Sleep -Milliseconds 1550
            Set-Low -26 $false
            $more=if($Action -eq 'Sustain'){$Seconds-5}else{2}
            for($i=0;$i -lt $more;$i++){
                Start-Sleep -Seconds 1
                $r=Get-ItemProperty $k
                if($r.Session -ne $now.Session -or $r.Quarantined -or !$r.DesktopBusy){throw 'Playback interrupted'}
            }
            $player.Stop()
            Wait-Drain $before (95*($more+5)) 2
        }
    }
}finally{
    try{$player.Stop();$player.Dispose();$data.Dispose()}finally{$volume.Restore();"Restored "+$volume.Status()}
}
"PASS Windows $Action"
