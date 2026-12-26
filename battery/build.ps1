param([switch]$RootDevice,[string]$Kit="$HOME\.nuget\y700-wdk-26100\arm\c",
      [string]$Linker='C:\Program Files\Microsoft Visual Studio\18\Community\VC\Tools\MSVC\14.52.36418\bin\Hostx64\x64\link.exe')
$ErrorActionPreference='Stop'
Push-Location "$PSScriptRoot\.."
try {
    $variant=if ($RootDevice) { 'root' } else { 'acpi' }
    $parts=if ($RootDevice) { 'compile' } else { 'compile','efi' }
    foreach ($part in $parts) {
        & wsl.exe -d AOSP -- bash "battery/$part.sh" $variant
        if ($LASTEXITCODE) { throw "$part failed" }
    }
    $w=if ($RootDevice) { (Resolve-Path .\out\battery-root-work).Path } else { (Resolve-Path .\out\battery-work).Path }
    $argsList=@('/nologo','/machine:arm64','/driver','/base:0x1c0000000','/section:.wdfctx,RW','/subsystem:native,10.00',
        '/entry:FxDriverEntry','/nodefaultlib','/dynamicbase','/nxcompat','/tsaware:no','/guard:cf','/release',
        '/opt:ref','/opt:icf','/debug:full','/incremental:no','/stack:0x40000',"/pdb:$w\Y700Battery.pdb",
        '/pdbaltpath:%_PDB%',"/out:$w\stage\Battery\Y700Battery.sys","/libpath:$Kit\Lib\10.0.26100.0\km\arm64",
        "/libpath:$Kit\Lib\wdf\kmdf\arm64\1.33","$w\driver.obj","$w\engine.obj","$w\QcomGlink.obj",
        'wdfdriverentry.lib','wdfldr.lib','battc.lib','wmilib.lib','bufferoverflowfastfailk.lib',
        'ntoskrnl.lib','hal.lib','libcntpr.lib')
    & $Linker @argsList
    if ($LASTEXITCODE) { throw 'Link failed' }
    & python.exe -B battery/sign.py $variant
    if ($LASTEXITCODE) { throw 'Signing failed' }
} finally { Pop-Location }
