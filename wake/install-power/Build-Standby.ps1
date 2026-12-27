param([string]$Wdk="$HOME\.nuget\y700-wdk-26100",[string]$Distro='AOSP')
$ErrorActionPreference='Stop'
Push-Location "$PSScriptRoot\..\.."
try{
    $work=(New-Item -ItemType Directory -Force -Path 'out\wake-work').FullName
    $kit="$Wdk\arm\c"
    $link='C:\Program Files\Microsoft Visual Studio\18\Community\VC\Tools\MSVC\14.52.36418\bin\Hostx64\x64\link.exe'
    & wsl.exe -d $Distro --exec bash wake/compile.sh standby-only
    if($LASTEXITCODE){throw 'ARM64 PON build or host tests failed'}
    # A new test key makes a different package. Keep it away from the
    # known-good binaries, certificate and manifest from the tablet.
    $runDir=Join-Path $work ("standby-"+[Guid]::NewGuid().ToString("N"))
    $out="$runDir\stage\Pon"
    $null=New-Item -Path $out -ItemType Directory -Force
    $flags=@('/nologo','/machine:arm64','/driver','/base:0x1c0000000','/subsystem:native,10.00',
        '/nodefaultlib','/dynamicbase','/nxcompat','/tsaware:no','/guard:cf','/release',
        '/opt:ref','/opt:icf','/debug:full','/incremental:no','/stack:0x40000','/pdbaltpath:%_PDB%',
        "/libpath:$kit\Lib\10.0.26100.0\km\arm64","/libpath:$kit\Lib\wdf\kmdf\arm64\1.33",
        'bufferoverflowfastfailk.lib','ntoskrnl.lib','hal.lib','libcntpr.lib',
        '/entry:FxDriverEntry','/section:.wdfctx,RW','wdfdriverentry.lib','wdfldr.lib','aux_klib.lib','vhfkm.lib',
        "/out:$out\Y7Pon.sys","/pdb:$runDir\Y7Pon.pdb","/map:$runDir\Y7Pon.map","$work\obj\standby.obj")
    & $link @flags
    if($LASTEXITCODE){throw 'PON link failed'}
    $inf=[IO.File]::ReadAllText((Resolve-Path wake\pon\Y7PonStandby.inf).Path)
    [IO.File]::WriteAllText("$out\Y7Pon.inf",($inf -replace '\r?\n',[Environment]::NewLine),[Text.Encoding]::ASCII)
    & "$Wdk\host\c\tools\10.0.26100.0\x64\infverif.exe" /w "$out\Y7Pon.inf"
    if($LASTEXITCODE){throw 'PON INF validation failed'}
    & python.exe -X utf8 -B wake/install-power/standby_package.py $Wdk $Distro $runDir
    if($LASTEXITCODE){throw 'PON patch signature or verification failed'}
    "Independent build: $runDir"
}finally{Pop-Location}
