param(
    [switch]$SkipCompile,
    [string]$Kit = "$HOME\.nuget\y700-wdk-26100\arm\c",
    [string]$HostKit = "$HOME\.nuget\y700-wdk-26100\host\c",
    [string]$Linker = 'C:\Program Files\Microsoft Visual Studio\18\Community\VC\Tools\MSVC\14.52.36418\bin\Hostx64\x64\link.exe'
)
$ErrorActionPreference = 'Stop'
Push-Location "$PSScriptRoot\.."
try {
    if (-not $SkipCompile) {
        # Ensure compile.sh has Unix LF before invoking bash in WSL
        $sh = [System.IO.File]::ReadAllText((Resolve-Path 'bt\compile.sh').Path).Replace("`r`n", "`n")
        [System.IO.File]::WriteAllText((Resolve-Path 'bt\compile.sh').Path, $sh, (New-Object System.Text.UTF8Encoding($false)))
        & wsl.exe -d AOSP -- bash bt/compile.sh
        if ($LASTEXITCODE) { throw 'bt/compile.sh failed' }
    }

    $Work = (Resolve-Path 'out\bt-work').Path
    $Stage = Join-Path $Work 'stage'
    $BtDir = Join-Path $Stage 'Bt'
    New-Item -ItemType Directory -Force -Path $BtDir, (Join-Path $Work 'symbols') | Out-Null

    & $Linker /nologo /machine:arm64 /driver /base:0x1c0000000 /subsystem:native,10.00 /version:10.00 `
        /entry:GsDriverEntry /nodefaultlib /dynamicbase /nxcompat /tsaware:no /guard:cf /release /opt:ref /opt:icf `
        /debug:full /incremental:no /stack:0x40000 `
        "/pdb:$Work\symbols\Y700Bt.pdb" '/pdbaltpath:%_PDB%' "/out:$BtDir\Y700Bt.sys" `
        "/libpath:$Kit\Lib\10.0.26100.0\km\arm64" `
        "$Work\bthx_driver.obj" "$Work\bt_core.obj" "$Work\Sm8750Rpmh.obj" `
        bufferoverflowfastfailk.lib ntoskrnl.lib hal.lib libcntpr.lib
    if ($LASTEXITCODE) { throw 'MSVC link failed for Y700Bt.sys' }

    # Write CRLF ASCII INF
    $infText = [System.IO.File]::ReadAllText((Resolve-Path 'bt\Y700Bt.inf').Path).Replace("`r`n", "`n").Replace("`n", "`r`n")
    [System.IO.File]::WriteAllText((Join-Path $BtDir 'Y700Bt.inf'), $infText, [System.Text.Encoding]::ASCII)

    $infverif = Join-Path $HostKit 'tools\10.0.26100.0\x64\infverif.exe'
    $inf2cat  = Join-Path $Kit 'bin\10.0.26100.0\x86\Inf2Cat.exe'
    $signtool = Join-Path $Kit 'bin\10.0.26100.0\x64\signtool.exe'

    & $infverif /w /v (Join-Path $BtDir 'Y700Bt.inf')
    if ($LASTEXITCODE) { throw 'infverif failed for Y700Bt.inf' }

    # Reuse the ALREADY-TRUSTED persistent Y700 test cert!
    $pfx = (Resolve-Path 'out\wifi-work\Y700Wifi-Test.pfx').Path
    $SigningPassword = $env:Y700_SIGN_PASSWORD
if (-not $env:Y700_SIGN_PASSWORD) { throw 'Set Y700_SIGN_PASSWORD first' }

    & $signtool sign /fd sha256 /f $pfx /p $SigningPassword (Join-Path $BtDir 'Y700Bt.sys')
    if ($LASTEXITCODE) { throw 'signtool failed for Y700Bt.sys' }

    & $inf2cat "/driver:$BtDir" /os:10_GE_ARM64
    if ($LASTEXITCODE) { throw 'Inf2Cat failed for Y700Bt' }

    & $signtool sign /fd sha256 /f $pfx /p $SigningPassword (Join-Path $BtDir 'y700bt.cat')
    if ($LASTEXITCODE) { throw 'signtool failed for y700bt.cat' }

    & $signtool sign /fd sha256 /f $pfx /p $SigningPassword (Join-Path $Stage 'Y700BtCtl.exe')
    if ($LASTEXITCODE) { throw 'signtool failed for Y700BtCtl.exe' }

    Write-Host "Signed Y700Bt stage successfully: $Stage"
} finally {
    Pop-Location
}
