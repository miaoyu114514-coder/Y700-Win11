$ErrorActionPreference='Stop'
Push-Location "$PSScriptRoot\.."
try {
    $kit="$HOME\.nuget\y700-wdk-26100\arm\c"
    $link='C:\Program Files\Microsoft Visual Studio\18\Community\VC\Tools\MSVC\14.52.36418\bin\Hostx64\x64\link.exe'
    & wsl.exe -d AOSP -u root -- bash keys/compile.sh
    if($LASTEXITCODE){throw 'Tests or compilation failed'}
    $w=(Resolve-Path out\keys-work).Path
    $flags=@('/nologo','/machine:arm64','/driver','/base:0x1c0000000','/section:.wdfctx,RW','/subsystem:native,10.00',
        '/entry:FxDriverEntry','/nodefaultlib','/dynamicbase','/nxcompat','/tsaware:no','/guard:cf','/release',
        '/opt:ref','/opt:icf','/debug:full','/incremental:no','/stack:0x40000',"/pdb:$w\Y700Keys.pdb",
        '/pdbaltpath:%_PDB%',"/out:$w\stage\Keys\Y700Keys.sys","/libpath:$kit\Lib\10.0.26100.0\km\arm64",
        "/libpath:$kit\Lib\wdf\kmdf\arm64\1.33","$w\keys.obj",'wdfdriverentry.lib','wdfldr.lib','bufferoverflowfastfailk.lib',
        'vhfkm.lib','aux_klib.lib','ntoskrnl.lib','hal.lib','libcntpr.lib')
    & $link @flags
    if($LASTEXITCODE){throw 'Link failed'}
    $bl=@($flags|ForEach-Object { $_.Replace('Y700Keys','Y700AuxBright').Replace('stage\Keys','stage\Bright').Replace('keys.obj','bright.obj') })
    & $link @bl /integritycheck
    if($LASTEXITCODE){throw 'Link brightness failed'}
    & python.exe -B keys/sign.py
    if($LASTEXITCODE){throw 'Sign failed'}
} finally { Pop-Location }
