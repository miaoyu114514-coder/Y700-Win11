param(
    [switch]$SkipCompile,
    [switch]$Unsigned,
    [string]$Distro='AOSP',
    [string]$Wdk="$HOME\.nuget\y700-wdk-26100",
    [string]$Linker='C:\Program Files\Microsoft Visual Studio\18\Community\VC\Tools\MSVC\14.52.36418\bin\Hostx64\x64\link.exe'
)
$ErrorActionPreference='Stop'
Push-Location (Join-Path $PSScriptRoot '..')
try {
    if(-not $SkipCompile){
        & wsl.exe -d $Distro --exec bash wake/compile.sh
        if($LASTEXITCODE){throw 'ARM64 build or host tests failed'}
    }
    & python.exe -B -X utf8 wake/board/audit.py
    if($LASTEXITCODE){throw 'Board reference check failed'}
    $kit=Join-Path $Wdk 'arm\c'
    $work=(Resolve-Path -LiteralPath 'out\wake-work').Path
    $stage=Join-Path $work 'stage'
    $null=New-Item -ItemType Directory -Force -Path "$work\symbols","$stage\Radio"
    $flags=@('/nologo','/machine:arm64','/driver','/base:0x1c0000000','/subsystem:native,10.00',
        '/nodefaultlib','/dynamicbase','/nxcompat','/tsaware:no','/guard:cf','/release',
        '/opt:ref','/opt:icf','/debug:full','/incremental:no','/stack:0x40000','/pdbaltpath:%_PDB%',
        "/libpath:$kit\Lib\10.0.26100.0\km\arm64","/libpath:$kit\Lib\wdf\kmdf\arm64\1.33",
        'bufferoverflowfastfailk.lib','ntoskrnl.lib','hal.lib','libcntpr.lib')
    $wdf=@('/entry:FxDriverEntry','/section:.wdfctx,RW','wdfdriverentry.lib','wdfldr.lib','aux_klib.lib')
    $api=@("$work\obj\bt_core.obj","$work\obj\rpmh.obj")
    function Build-WakeImage([string]$folder,[string]$name,[string[]]$additional){
        $null=New-Item -ItemType Directory -Force -Path "$stage\$folder"
        & $Linker @flags @additional "/out:$stage\$folder\$name.sys" "/pdb:$work\symbols\$name.pdb"
        if($LASTEXITCODE){throw "$name link failed"}
    }
    function Write-WakeInf([string]$src,[string]$dest){
        $text=[IO.File]::ReadAllText((Resolve-Path -LiteralPath $src).Path)
        if($text.Contains('$'+'{')){throw "Unexpanded INF variable $src"}
        [IO.File]::WriteAllText("$stage\$dest",($text -replace '\r?\n',[Environment]::NewLine),[Text.Encoding]::ASCII)
    }
    Build-WakeImage 'Pon' 'Y7Pon' ($wdf+@("$work\obj\pon.obj",'vhfkm.lib'))
    Build-WakeImage 'Bus' 'Y7BtWake' ($wdf+@("$work\obj\irq_core.obj","$work\obj\bus.obj"))
    Build-WakeImage 'Keys' 'Y700Keys' ($wdf+@("$work\obj\keys.obj",'vhfkm.lib'))
    Build-WakeImage 'RootRx' 'Y700Bt' ($api+@('/entry:GsDriverEntry',"$work\obj\root.obj"))
    Write-WakeInf 'wake/pon/Y7Pon.inf' 'Pon/Y7Pon.inf'
    Write-WakeInf 'wake/bus/Y7BtWake.inf' 'Bus/Y7BtWake.inf'
    Write-WakeInf 'wake/bus/Y7Radio.inf' 'Radio/Y7Radio.inf'
    Write-WakeInf 'keys/Y700Keys.inf' 'Keys/Y700Keys.inf'
    Write-WakeInf 'bt/Y700Bt.inf' 'RootRx/Y700Bt.inf'
    $verify="$Wdk\host\c\tools\10.0.26100.0\x64\infverif.exe"
    $infs=@(Get-ChildItem -Path "$stage\*\*.inf" -File|ForEach-Object {$_.FullName})
    if($infs.Count -ne 5){throw 'Missing or stray staged INF'}
    & $verify '/w' @infs
    if($LASTEXITCODE){throw 'INF verification failed'}
    if(!$Unsigned){
        & python.exe -B -X utf8 wake/package.py --wdk $Wdk --distro $Distro
        if($LASTEXITCODE){throw 'Package failed'}
    }
} finally {
    Pop-Location
}
