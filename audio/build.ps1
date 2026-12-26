param([switch]$Aux,[switch]$Pair,[switch]$Probe,[switch]$SpeakerOnly,[switch]$SkipCompile,[string]$Kit="$HOME\.nuget\y700-wdk-26100\arm\c",[string]$Linker='C:\Program Files\Microsoft Visual Studio\18\Community\VC\Tools\MSVC\14.52.36418\bin\Hostx64\x64\link.exe')
$ErrorActionPreference='Stop'
Push-Location "$PSScriptRoot\.."
try {
    if(($Probe -and $SpeakerOnly) -or ($Pair -and ($Probe -or $SpeakerOnly))){throw 'Select one variant'}
    if($Aux -and ($Probe -or $Pair -or $SpeakerOnly)){throw 'Use -Aux alone'}
    $variant=if($Aux){'aux'}elseif($Pair){'pair'}elseif($Probe){'probe'}elseif($SpeakerOnly){'speaker'}else{'full'}
    if(!$SkipCompile){
        & wsl.exe -d AOSP -u root -- bash audio/compile.sh $variant
        if($LASTEXITCODE){throw 'Compile failed'}
    }
    $w=(Resolve-Path .\out\audio-work).Path
    if($Aux){$w=Join-Path $w 'auxos'}
    if($Pair){$w=Join-Path $w "stereo-0116"}
    if($Probe){$w=Join-Path $w probe}
    if($SpeakerOnly){$w=Join-Path $w 'speaker-only'}
    function Build-ArmDriver([string]$Name,[string[]]$Objects,[string[]]$Libraries){
        $arguments=@('/nologo','/machine:arm64','/driver','/base:0x1c0000000','/section:.wdfctx,RW','/subsystem:native,10.00',
            '/entry:FxDriverEntry','/nodefaultlib','/dynamicbase','/nxcompat','/tsaware:no','/guard:cf','/release',
            '/opt:ref','/opt:icf','/debug:full','/incremental:no','/stack:0x40000',"/pdb:$w\Y700$Name.pdb",
            '/pdbaltpath:%_PDB%',"/out:$w\stage\$Name\Y700$Name.sys","/libpath:$Kit\Lib\10.0.26100.0\km\arm64",
            "/libpath:$Kit\Lib\wdf\kmdf\arm64\1.33",'wdfdriverentry.lib','wdfldr.lib','bufferoverflowfastfailk.lib',
            'ntoskrnl.lib','hal.lib','libcntpr.lib')
        $arguments+=@($Objects|ForEach-Object {"$w\$_.obj"});$arguments+=$Libraries
        & $Linker @arguments
        if($LASTEXITCODE){throw "Link failed for $Name"}
    }
    if($Aux){Build-ArmDriver Speaker @('speaker','board','Sm8750Gpr','Sm8750AudioReach','AudioSequence') @("$Kit\Lib\10.0.26100.0\km\arm64\acx\km\1.1\acxstub.lib",'ksguid.lib','aux_klib.lib')}
    elseif($Probe){Build-ArmDriver Speaker @('speaker','board') @()}
    elseif(!$SpeakerOnly -and !$Aux){
        $wf=(Resolve-Path .\out\wifi-work).Path
        $knownObjects=@{
            'wifi_core.obj'='948EC22B7D2E348352CF57DB249843E116B4D20A7588128BE5D718B535CA1898'
            'Sm8750Rpmh.obj'='ABC29E97651A63C8901EB8E813DC542A5285BA523017018A167CD46F25C76645'
            'WifiQrtr.obj'='B5BE03EBF080BDFC80DD05F42BE7807B911FB6DC1DA4CB1C70C7AAB5EE08AB58'
        }
        foreach($name in $knownObjects.Keys){
            if((Get-FileHash -LiteralPath "$wf\$name").Hash -ne $knownObjects[$name]){throw "Recheck compatibility with the current Wi-Fi driver before linking $name"}
        }
        & $Linker /nologo /machine:arm64 /driver /base:0x1c0000000 /subsystem:native,10.00 /version:10.00 `
            /entry:GsDriverEntry /nodefaultlib /dynamicbase /nxcompat /tsaware:no /guard:cf /release /opt:ref /opt:icf `
            /debug:full /incremental:no /stack:0x40000 "/pdb:$w\Y700Wifi.pdb" '/pdbaltpath:%_PDB%' `
            "/out:$w\stage\Wifi\Y700Wifi.sys" "/libpath:$Kit\Lib\10.0.26100.0\km\arm64" `
            "$w\wifi_audio.obj" "$w\window.obj" "$wf\wifi_core.obj" "$wf\Sm8750Rpmh.obj" "$wf\WifiQrtr.obj" `
            ndis.lib bufferoverflowfastfailk.lib ntoskrnl.lib hal.lib libcntpr.lib
        if($LASTEXITCODE){throw 'Link failed for Wifi'}
        if(!$Pair){Build-ArmDriver Battery @('driver','engine','QcomGlink') @('battc.lib','wmilib.lib')}
    }
    if(!$Probe -and !$Aux){
        Build-ArmDriver Speaker @('speaker','board','Sm8750Gpr','Sm8750AudioReach','AudioSequence') @("$Kit\Lib\10.0.26100.0\km\arm64\acx\km\1.1\acxstub.lib",'ksguid.lib')
    }
    & python.exe -B audio/sign.py $variant
    if($LASTEXITCODE){throw 'Sign failed'}
} finally {Pop-Location}
