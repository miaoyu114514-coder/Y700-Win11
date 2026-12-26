# Evaluate just the pure result checker, with no registry access, hardware or installs.
$ErrorActionPreference='Stop'
$err=$null
$tok=$null
$tree=[Management.Automation.Language.Parser]::ParseFile((Resolve-Path "$PSScriptRoot\..\auxos\Test-Aux.ps1").Path,[ref]$tok,[ref]$err)
if($err.Count){throw $err[0]}
$checker=@($tree.EndBlock.Statements | Where-Object { $_ -is [Management.Automation.Language.FunctionDefinitionAst] -and $_.Name -eq 'Assert-AuxResult'})
if($checker.Count -ne 1){throw 'Missing pure result checker'}
. ([scriptblock]::Create($checker[0].Extent.Text))
$count=0
foreach($stage in 0..7){
    $mode=if($stage -ge 6){$stage}elseif($stage){1}else{2}
    $b=@{Session=4096;LastMode=2}
    $r=@{Session=4608;Stage=$stage;Result=0;LastMode=$mode;Quarantined=0;Powered=0;BenchPackets=92}
    if($stage -notin 1,3,4){$r+=@{BoardError=0;Chip34=0x2308;Chip37=0x2308;Fmt34=0x24e8;Fmt37=0x28e8;Ctl34=0xd343;Ctl37=0xd343}}
    if($stage -in 1,2,5,6,7){$r+=@{SpfReady=1;ChannelClosed=1;RouterFault=0;CloseRc=0;GlinkRc=0;PacketsRx=19;PacketsTx=19}}
    if($stage -eq 2){$r+=@{GraphState=4;GraphError=0;GraphTimeouts=0;UndosFailed=0;GraphAnswers=18;ClockLocked=1;Sys34=0x11;Sys37=0x11}}
    if($stage -ge 3){$r+=@{VcmVersion=2;VcmSize=416;VcmMagic=0x49554d4d;VcmCount=1;VcmBank=54;VcmKind=4;VcmError=0;VcmClosed=1;WindowIdle=1;WindowPinned=0}}
    if($stage -ge 4){$r+=@{VcmIova=0x1000000;VcmUnback=1}}
    if($stage -ge 5){
        $r+=@{GraphState=4;GraphError=0;GraphTimeouts=0;UndosFailed=0;GraphAnswers=20;ClockLocked=1;Sys34=0x211;Sys37=0x211;
            PeriodsSent=119;PeriodsDone=119;InFlight=0;Errors=0;Late=0;UnmapAck=1;LeftPeak=0;RightPeak=0;SilentChecks=2}
        $r.PacketsTx=$r.PacketsRx=140
        if($stage -eq 6){$r.LeftPeak=117}
        if($stage -eq 7){$r.RightPeak=117}
    }
    Assert-AuxResult 0 $r $stage $mode $b 25 25
    foreach($field in $r.Keys){
        foreach($action in 'wrong','missing'){
            $bad=$r.Clone();$bad.Remove($field)
            if($action -eq 'wrong'){$bad[$field]=if($r[$field]){0}else{1}}
            $failed=$false
            try{Assert-AuxResult 0 $bad $stage $mode $b 25 25}catch{$failed=$true}
            if(!$failed){throw "accepted $field $action in stage $stage"}
            $count++
        }
    }
    foreach($case in 1,2,3){
        $failed=$false
        $prior=if($case -eq 1){$r}else{$b}
        try{Assert-AuxResult ([int]($case -eq 2)) $r $stage $mode $prior 25 (25+[int]($case -eq 3))}catch{$failed=$true}
        if(!$failed){throw 'accepted stale, failure, or mismatched epoch'}
        $count++
    }
}
"PASS PS $($PSVersionTable.PSVersion) syntax, 8 AuxOS test stages, $count invalid or stale results rejected"
