param([string]$Kit="$HOME\.nuget\y700-wdk-26100\arm\c",
      [string]$Linker='C:\Program Files\Microsoft Visual Studio\18\Community\VC\Tools\MSVC\14.52.36418\bin\Hostx64\x64\link.exe')
$ErrorActionPreference='Stop'
$Work=(Resolve-Path "$PSScriptRoot\..\..\out\drivers-work").Path
foreach ($name in 'Backlight','Touch') {
    & $Linker /nologo /machine:arm64 /driver /base:0x1c0000000 /section:.wdfctx,RW /subsystem:native,10.00 /version:10.00 /entry:FxDriverEntry /nodefaultlib /dynamicbase /nxcompat /tsaware:no /guard:cf /release /opt:ref /opt:icf /debug:full /incremental:no /stack:0x40000 `
        "/pdb:$Work\symbols\Y700$name.pdb" '/pdbaltpath:%_PDB%' "/out:$Work\stage\$name\Y700$name.sys" `
        "/libpath:$Kit\Lib\10.0.26100.0\km\arm64" "/libpath:$Kit\Lib\wdf\kmdf\arm64\1.33" `
        "$Work\$name.obj" wdfdriverentry.lib wdfldr.lib vhfkm.lib bufferoverflowfastfailk.lib ntoskrnl.lib hal.lib libcntpr.lib
    if($LASTEXITCODE) { throw "Microsoft link failed for $name" }
}
