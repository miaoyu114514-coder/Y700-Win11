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
        $sh = [System.IO.File]::ReadAllText((Resolve-Path 'display_kmdod\compile.sh').Path).Replace("`r`n", "`n")
        [System.IO.File]::WriteAllText((Resolve-Path 'display_kmdod\compile.sh').Path, $sh, (New-Object System.Text.UTF8Encoding($false)))
        & wsl.exe -d AOSP -- bash display_kmdod/compile.sh
        if ($LASTEXITCODE) { throw 'display_kmdod/compile.sh failed' }
    }

    $Work = (Resolve-Path 'out\display-work').Path
    $Stage = Join-Path $Work 'stage'
    $PkgDir = Join-Path $Stage 'Display'
    New-Item -ItemType Directory -Force -Path $PkgDir, (Join-Path $Work 'symbols') | Out-Null

    $Objs = @(
        "$Work\obj\bdd.obj",
        "$Work\obj\bdd_ddi.obj",
        "$Work\obj\bdd_dmm.obj",
        "$Work\obj\bdd_util.obj",
        "$Work\obj\bltfuncs.obj",
        "$Work\obj\blthw.obj",
        "$Work\obj\memory.obj",
        "$Work\obj\y700_bright.obj"
    )

    & $Linker /nologo /machine:arm64 /driver /base:0x1c0000000 /subsystem:native,10.00 /version:10.00 `
        /entry:GsDriverEntry /nodefaultlib /dynamicbase /nxcompat /tsaware:no /guard:cf /integritycheck /release /opt:ref /opt:icf `
        /debug:full /incremental:no /stack:0x40000 `
        "/pdb:$Work\symbols\Y700Display.pdb" '/pdbaltpath:%_PDB%' "/out:$PkgDir\Y700Display.sys" `
        "/libpath:$Kit\Lib\10.0.26100.0\km\arm64" `
        @Objs `
        displib.lib bufferoverflowfastfailk.lib ntoskrnl.lib hal.lib libcntpr.lib
    if ($LASTEXITCODE) { throw 'MSVC link failed for Y700Display.sys' }

    $infText = [System.IO.File]::ReadAllText((Resolve-Path 'display_kmdod\Y700Display.inf').Path).Replace("`r`n", "`n").Replace("`n", "`r`n")
    [System.IO.File]::WriteAllText((Join-Path $PkgDir 'Y700Display.inf'), $infText, [System.Text.Encoding]::ASCII)

    $infverif = Join-Path $HostKit 'tools\10.0.26100.0\x64\infverif.exe'
    $inf2cat  = Join-Path $Kit 'bin\10.0.26100.0\x86\Inf2Cat.exe'
    $signtool = Join-Path $Kit 'bin\10.0.26100.0\x64\signtool.exe'

    & $infverif /w /v (Join-Path $PkgDir 'Y700Display.inf')
    if ($LASTEXITCODE) { throw 'infverif failed for Y700Display.inf' }

    $pfx = (Resolve-Path 'out\wifi-work\Y700Wifi-Test.pfx').Path
    $SigningPassword = $env:Y700_SIGN_PASSWORD
if (-not $env:Y700_SIGN_PASSWORD) { throw 'Set Y700_SIGN_PASSWORD first' }

    & $signtool sign /fd sha256 /f $pfx /p $SigningPassword (Join-Path $PkgDir 'Y700Display.sys')
    if ($LASTEXITCODE) { throw 'signtool failed for Y700Display.sys' }

    & $inf2cat "/driver:$PkgDir" /os:10_GE_ARM64
    if ($LASTEXITCODE) { throw 'Inf2Cat failed for Y700Display' }

    & $signtool sign /fd sha256 /f $pfx /p $SigningPassword (Join-Path $PkgDir 'y700display.cat')
    if ($LASTEXITCODE) { throw 'signtool failed for y700display.cat' }

    Get-ChildItem $PkgDir | Format-Table Name, Length, LastWriteTime
    Write-Host "BUILD + INFVERIF + SIGN OK: $PkgDir"
} finally {
    Pop-Location
}
