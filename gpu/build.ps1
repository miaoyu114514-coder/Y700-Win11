param(
    [switch]$SkipCompile,
    [string]$Kit = "$HOME\.nuget\y700-wdk-26100\arm\c",
    [string]$Linker = 'C:\Program Files\Microsoft Visual Studio\18\Community\VC\Tools\MSVC\14.52.36418\bin\Hostx64\x64\link.exe'
)
$ErrorActionPreference = 'Stop'
Push-Location "$PSScriptRoot\.."
try {
    if (-not $SkipCompile) {
        $sh = [System.IO.File]::ReadAllText((Resolve-Path 'gpu\compile.sh').Path).Replace("`r`n", "`n")
        [System.IO.File]::WriteAllText((Resolve-Path 'gpu\compile.sh').Path, $sh, (New-Object System.Text.UTF8Encoding($false)))
        & wsl.exe -d AOSP -- bash gpu/compile.sh
        if ($LASTEXITCODE) { throw 'gpu/compile.sh failed' }
    }

    $Work  = (Resolve-Path 'out\gpu-work').Path
    $Obj   = Join-Path $Work 'obj'
    $Stage = Join-Path $Work 'stage'
    $objs  = (Get-ChildItem -Path $Obj -Filter '*.obj' | ForEach-Object { $_.FullName })

    & $Linker /nologo /machine:arm64 /driver /base:0x1c0000000 /subsystem:native,10.00 /version:10.00 `
        /entry:DriverEntry /nodefaultlib /dynamicbase /nxcompat /tsaware:no /integritycheck /release /opt:ref /opt:icf `
        /incremental:no /stack:0x40000 `
        "/out:$Stage\Y700A830.sys" `
        "/libpath:$Kit\Lib\10.0.26100.0\km\arm64" `
        @objs ntoskrnl.lib hal.lib
    if ($LASTEXITCODE) { throw 'MSVC link failed for Y700A830.sys' }

    $signtool = Join-Path $Kit 'bin\10.0.26100.0\x64\signtool.exe'
    $pfx = (Resolve-Path 'out\wifi-work\Y700Wifi-Test.pfx').Path
    $SigningPassword = $env:Y700_SIGN_PASSWORD
if (-not $env:Y700_SIGN_PASSWORD) { throw 'Set Y700_SIGN_PASSWORD first' }

    & $signtool sign /fd sha256 /f $pfx /p $SigningPassword (Join-Path $Stage 'Y700A830.sys')
    if ($LASTEXITCODE) { throw 'signtool failed for Y700A830.sys' }

    & $signtool sign /fd sha256 /f $pfx /p $SigningPassword (Join-Path $Stage 'Y700A830Ctl.exe')
    if ($LASTEXITCODE) { throw 'signtool failed for Y700A830Ctl.exe' }

    Write-Host "Signed Y700A830 stage successfully: $Stage"
} finally {
    Pop-Location
}
