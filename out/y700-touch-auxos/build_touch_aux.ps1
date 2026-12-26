$ErrorActionPreference = 'Stop'
$OutDir = $PSScriptRoot
$Kit = "$HOME\.nuget\y700-wdk-26100\arm\c"
$Linker = 'C:\Program Files\Microsoft Visual Studio\18\Community\VC\Tools\MSVC\14.52.36418\bin\Hostx64\x64\link.exe'
$Inf2Cat = "$Kit\bin\10.0.26100.0\x86\Inf2Cat.exe"
$SignTool = "$Kit\bin\10.0.26100.0\x64\signtool.exe"
$Pfx = (Join-Path $PSScriptRoot "..\..\out\wifi-work\Y700Wifi-Test.pfx")
$SigningPassword = $env:Y700_SIGN_PASSWORD
if (-not $env:Y700_SIGN_PASSWORD) { throw 'Set Y700_SIGN_PASSWORD first' }

$RootDir = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
New-Item -ItemType Directory -Force -Path "$RootDir\out\drivers-work" | Out-Null
& python.exe -B "$RootDir\drivers\build\firmware.py" "$RootDir\out\drivers-work\firmware.inc"
if ($LASTEXITCODE) { throw 'Missing or invalid Novatek firmware' }
Write-Host "[1/4] Compiling driver_aux.c via WSL Clang..."
Push-Location $PSScriptRoot
try { & wsl.exe -d AOSP -- bash ./compile_aux.sh } finally { Pop-Location }
if ($LASTEXITCODE -ne 0) { throw "Clang compile failed ($LASTEXITCODE)" }

Write-Host "[2/4] Linking Y700TouchAux.sys via MSVC ARM64 link.exe..."
New-Item -ItemType Directory -Force -Path "$OutDir\pkg" | Out-Null
Copy-Item "$OutDir\Y700TouchAux.inf" "$OutDir\pkg\Y700TouchAux.inf" -Force
& $Linker /nologo /machine:arm64 /driver /base:0x1c0000000 /section:.wdfctx,RW /subsystem:native,10.00 /version:10.00 `
  /entry:FxDriverEntry /nodefaultlib /dynamicbase /nxcompat /tsaware:no /guard:cf /release /opt:ref /opt:icf `
  /debug:full /incremental:no /stack:0x40000 `
  "/pdb:$OutDir\Y700TouchAux.pdb" '/pdbaltpath:%_PDB%' "/out:$OutDir\pkg\Y700TouchAux.sys" `
  "/libpath:$Kit\Lib\10.0.26100.0\km\arm64" "/libpath:$Kit\Lib\wdf\kmdf\arm64\1.33" `
  "$OutDir\TouchAux.obj" wdfdriverentry.lib wdfldr.lib vhfkm.lib bufferoverflowfastfailk.lib ntoskrnl.lib hal.lib libcntpr.lib
if ($LASTEXITCODE -ne 0) { throw "MSVC link failed ($LASTEXITCODE)" }

& $SignTool sign /v /fd SHA256 /f $Pfx /p $SigningPassword "$OutDir\pkg\Y700TouchAux.sys"
if ($LASTEXITCODE -ne 0) { throw "signtool sys failed ($LASTEXITCODE)" }
Write-Host "[3/4] Generating catalog y700touchaux.cat via Inf2Cat..."
& $Inf2Cat "/driver:$OutDir\pkg" "/os:10_GE_ARM64" "/uselocaltime"
if ($LASTEXITCODE -ne 0) { throw "Inf2Cat failed ($LASTEXITCODE)" }

Write-Host "[4/4] Signing y700touchaux.cat..."
& $SignTool sign /v /fd SHA256 /f $Pfx /p $SigningPassword "$OutDir\pkg\y700touchaux.cat"
if ($LASTEXITCODE -ne 0) { throw "signtool cat failed ($LASTEXITCODE)" }

Write-Host "SUCCESS: Built and signed $OutDir\pkg\" -ForegroundColor Green
Get-ChildItem "$OutDir\pkg" | Select-Object Name, Length | Format-Table -AutoSize
