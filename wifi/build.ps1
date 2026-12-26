param(
    [string]$Kit = "$HOME\.nuget\y700-wdk-26100\arm\c",
    [string]$Linker = 'C:\Program Files\Microsoft Visual Studio\18\Community\VC\Tools\MSVC\14.52.36418\bin\Hostx64\x64\link.exe'
)
$ErrorActionPreference = 'Stop'
Push-Location "$PSScriptRoot\.."
try {
    & python -B wifi/gen_board_hdr.py
    if ($LASTEXITCODE) { throw 'gen_board_hdr.py failed' }

    & wsl.exe -d AOSP -- bash wifi/compile.sh
    if ($LASTEXITCODE) { throw 'wifi/compile.sh failed' }

    $Work = (Resolve-Path 'out\wifi-work').Path
    & $Linker /nologo /machine:arm64 /driver /base:0x1c0000000 /subsystem:native,10.00 /version:10.00 `
        /entry:GsDriverEntry /nodefaultlib /dynamicbase /nxcompat /tsaware:no /guard:cf /release /opt:ref /opt:icf `
        /debug:full /incremental:no /stack:0x40000 `
        "/pdb:$Work\symbols\Y700Wifi.pdb" '/pdbaltpath:%_PDB%' "/out:$Work\stage\Wifi\Y700Wifi.sys" `
        "/libpath:$Kit\Lib\10.0.26100.0\km\arm64" `
        "$Work\ndis_driver.obj" "$Work\wifi_core.obj" "$Work\Sm8750Rpmh.obj" "$Work\WifiQrtr.obj" `
        ndis.lib bufferoverflowfastfailk.lib ntoskrnl.lib hal.lib libcntpr.lib
    if ($LASTEXITCODE) { throw 'MSVC link failed for Y700Wifi.sys' }

    & python -B wifi/sign.py
    if ($LASTEXITCODE) { throw 'wifi/sign.py failed' }
} finally {
    Pop-Location
}
