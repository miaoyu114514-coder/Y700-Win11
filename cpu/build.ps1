param(
    [string]$Kit = "$HOME\.nuget\y700-wdk-26100\arm\c",
    [string]$Linker = 'C:\Program Files\Microsoft Visual Studio\18\Community\VC\Tools\MSVC\14.52.36418\bin\Hostx64\x64\link.exe'
)
$ErrorActionPreference = 'Stop'
Push-Location "$PSScriptRoot\.."
try {
    $sh = [System.IO.File]::ReadAllText((Resolve-Path 'cpu\compile.sh').Path).Replace("`r`n", "`n")
    [System.IO.File]::WriteAllText((Resolve-Path 'cpu\compile.sh').Path, $sh, (New-Object System.Text.UTF8Encoding($false)))
    & wsl.exe -d AOSP -- bash cpu/compile.sh
    if ($LASTEXITCODE) { throw 'cpu/compile.sh failed' }

    $Work  = (Resolve-Path 'out\cpu-work').Path
    $Stage = Join-Path $Work 'stage'

    & $Linker /nologo /machine:arm64 /driver /base:0x1c0000000 /subsystem:native,10.00 /version:10.00 `
        /entry:GsDriverEntry /nodefaultlib /dynamicbase /nxcompat /tsaware:no /guard:cf /integritycheck /release /opt:ref /opt:icf `
        /incremental:no /stack:0x40000 `
        "/out:$Stage\Y700ScmiPerf.sys" `
        "/libpath:$Kit\Lib\10.0.26100.0\km\arm64" `
        "$Work\Y700ScmiPerf.obj" bufferoverflowfastfailk.lib ntoskrnl.lib hal.lib libcntpr.lib
    if ($LASTEXITCODE) { throw 'MSVC link failed for Y700ScmiPerf.sys' }

    $signtool = Join-Path $Kit 'bin\10.0.26100.0\x64\signtool.exe'
    $pfx = (Resolve-Path 'out\wifi-work\Y700Wifi-Test.pfx').Path
    $SigningPassword = $env:Y700_SIGN_PASSWORD
if (-not $env:Y700_SIGN_PASSWORD) { throw 'Set Y700_SIGN_PASSWORD first' }

    & $signtool sign /fd sha256 /f $pfx /p $SigningPassword (Join-Path $Stage 'Y700ScmiPerf.sys')
    if ($LASTEXITCODE) { throw 'signtool failed for Y700ScmiPerf.sys' }

    & $signtool sign /fd sha256 /f $pfx /p $SigningPassword (Join-Path $Stage 'Y700CpuCtl.exe')
    if ($LASTEXITCODE) { throw 'signtool failed for Y700CpuCtl.exe' }

    Write-Host "Signed Y700ScmiPerf stage successfully: $Stage"
} finally {
    Pop-Location
}
