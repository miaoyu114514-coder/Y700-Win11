# No registry access, device control or script activation. Evaluate pure functions only.
$ErrorActionPreference='Stop'
$errs=$null
$tokens=$null
$tree=[Management.Automation.Language.Parser]::ParseFile((Resolve-Path "$PSScriptRoot\..\Test-Stereo.ps1").Path,[ref]$tokens,[ref]$errs)
if($errs.Count){throw $errs[0]}
foreach($item in $tree.EndBlock.Statements){
    if($item -is [Management.Automation.Language.FunctionDefinitionAst] -and $item.Name -in 'New-StereoPermit','Test-StereoResult'){
        . ([scriptblock]::Create($item.Extent.Text))
    }
}
$epoch=[UInt64]134425842180463850
$end=[UInt64]5845432
$buf=New-StereoPermit $epoch $end 1
if($buf -isnot [byte[]] -or $buf.Length -ne 24 -or [BitConverter]::ToUInt64($buf,0) -ne $epoch -or
   [BitConverter]::ToUInt64($buf,8) -ne $end -or [BitConverter]::ToUInt64($buf,16) -ne 1){throw 'Gate layout mismatch'}
$r=@{ResourceStep=860;Result=0;LastMode=1;UnmapAck=1;WindowIdle=1;WindowPinned=0;GraphTimeouts=0;UndosFailed=0;
  SmmuFault=0;Errors=0;Late=0;PeriodsDone=65;PeriodsSent=65;Chip34=0x2308;Chip37=0x2308;BoardError=0;Powered=0;
  Fmt34=0x24e8;Fmt37=0x28e8;Sys34=0x211;Sys37=0x211}
if(!(Test-StereoResult $r)){throw 'Expected pass'}
foreach($field in $r.Keys){
    $bad=$r.Clone();$bad.Remove($field)
    if(Test-StereoResult $bad){throw "Accepted missing $field"}
    $bad[$field]=if($r[$field] -eq 0){1}else{0}
    if(Test-StereoResult $bad){throw "Accepted invalid $field"}
}
'PASS PowerShell syntax, 24-byte permit, clean DSP case and 44 missing/incorrect fields'
