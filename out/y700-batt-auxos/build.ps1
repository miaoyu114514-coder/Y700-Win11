$ErrorActionPreference = 'Stop'
$Kit = "$HOME\.nuget\y700-wdk-26100\arm\c"
$HostKit = "$HOME\.nuget\y700-wdk-26100\host\c"
$Linker = 'C:\Program Files\Microsoft Visual Studio\18\Community\VC\Tools\MSVC\14.52.36418\bin\Hostx64\x64\link.exe'
$Pfx = (Join-Path $PSScriptRoot "..\..\out\wifi-work\Y700Wifi-Test.pfx")
$PfxPass = $env:Y700_SIGN_PASSWORD
if (-not $env:Y700_SIGN_PASSWORD) { throw 'Set Y700_SIGN_PASSWORD first' }
$Dir = $PSScriptRoot
$Pkg = Join-Path $Dir 'pkg'
New-Item -ItemType Directory -Force -Path $Pkg, (Join-Path $Dir 'symbols') | Out-Null

$shPath = Join-Path $Dir 'compile.sh'
$sh = [System.IO.File]::ReadAllText($shPath).Replace("`r`n", "`n")
[System.IO.File]::WriteAllText($shPath, $sh, (New-Object System.Text.UTF8Encoding($false)))

Push-Location $PSScriptRoot
try { & wsl.exe -d AOSP -- bash ./compile.sh } finally { Pop-Location }
if ($LASTEXITCODE -ne 0) { throw "compile.sh failed ($LASTEXITCODE)" }

$SysOut = Join-Path $Pkg 'Y700AuxBatt.sys'
& $Linker /nologo /machine:arm64 /driver /base:0x1c0000000 /section:.wdfctx,RW `
    /subsystem:native,10.00 /version:10.00 /entry:FxDriverEntry /nodefaultlib `
    /dynamicbase /nxcompat /tsaware:no /guard:cf /integritycheck /release /opt:ref /opt:icf `
    /debug:full /incremental:no /stack:0x40000 `
    "/pdb:$Dir\symbols\Y700AuxBatt.pdb" '/pdbaltpath:%_PDB%' `
    "/out:$SysOut" `
    "/libpath:$Kit\Lib\10.0.26100.0\km\arm64" `
    "/libpath:$Kit\Lib\wdf\kmdf\arm64\1.33" `
    "$Dir\Y700AuxBatt.obj" `
    wdfdriverentry.lib wdfldr.lib bufferoverflowfastfailk.lib ntoskrnl.lib hal.lib wmilib.lib battc.lib libcntpr.lib
if ($LASTEXITCODE -ne 0) { throw "Link failed ($LASTEXITCODE)" }

$infPath = Join-Path $Pkg 'Y700AuxBatt.inf'
$infText = [System.IO.File]::ReadAllText($infPath).Replace("`r`n", "`n").Replace("`n", "`r`n")
[System.IO.File]::WriteAllText($infPath, $infText, [System.Text.Encoding]::ASCII)

$infverif = Join-Path $HostKit 'tools\10.0.26100.0\x64\infverif.exe'
$inf2cat  = Join-Path $Kit 'bin\10.0.26100.0\x86\Inf2Cat.exe'
$signtool = Join-Path $Kit 'bin\10.0.26100.0\x64\signtool.exe'

& $infverif /w /v $infPath
if ($LASTEXITCODE -ne 0) { throw "infverif failed ($LASTEXITCODE)" }

& $signtool sign /fd sha256 /f $Pfx /p $PfxPass $SysOut
if ($LASTEXITCODE -ne 0) { throw "signtool sys failed ($LASTEXITCODE)" }

& $inf2cat "/driver:$Pkg" /os:10_GE_ARM64
if ($LASTEXITCODE -ne 0) { throw "Inf2Cat failed ($LASTEXITCODE)" }

& $signtool sign /fd sha256 /f $Pfx /p $PfxPass (Join-Path $Pkg 'y700auxbatt.cat')
if ($LASTEXITCODE -ne 0) { throw "signtool cat failed ($LASTEXITCODE)" }

& $signtool sign /fd sha256 /f $Pfx /p $PfxPass (Join-Path $Dir 'Y700BattCtl.exe')
if ($LASTEXITCODE -ne 0) { throw "signtool ctl failed ($LASTEXITCODE)" }

Write-Host "BUILD + SIGN OK: $Pkg + Y700BattCtl.exe"
