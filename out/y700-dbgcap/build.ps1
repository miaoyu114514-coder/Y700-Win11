$ErrorActionPreference = 'Stop'
$OutDir = $PSScriptRoot
$Kit = "$HOME\.nuget\y700-wdk-26100\arm\c"
$Linker = 'C:\Program Files\Microsoft Visual Studio\18\Community\VC\Tools\MSVC\14.52.36418\bin\Hostx64\x64\link.exe'
$SignTool = "$Kit\bin\10.0.26100.0\x64\signtool.exe"
$Pfx = (Join-Path $PSScriptRoot "..\..\out\wifi-work\Y700Wifi-Test.pfx")
$SigningPassword = $env:Y700_SIGN_PASSWORD
if (-not $env:Y700_SIGN_PASSWORD) { throw 'Set Y700_SIGN_PASSWORD first' }

Push-Location $PSScriptRoot
try { & wsl.exe -d AOSP -- bash ./compile.sh } finally { Pop-Location }
if ($LASTEXITCODE -ne 0) { throw "compile failed ($LASTEXITCODE)" }

& $Linker /nologo /machine:arm64 /driver /base:0x1c0000000 /subsystem:native,10.00 /version:10.00 `
  /entry:DriverEntry /nodefaultlib /dynamicbase /nxcompat /tsaware:no /guard:cf /release /opt:ref /opt:icf /incremental:no `
  "/out:$OutDir\Y700DbgCap.sys" "/libpath:$Kit\Lib\10.0.26100.0\km\arm64" `
  "$OutDir\Y700DbgCap.obj" bufferoverflowfastfailk.lib ntoskrnl.lib hal.lib libcntpr.lib
if ($LASTEXITCODE -ne 0) { throw "link failed ($LASTEXITCODE)" }

& $SignTool sign /v /fd SHA256 /f $Pfx /p $SigningPassword "$OutDir\Y700DbgCap.sys"
if ($LASTEXITCODE -ne 0) { throw "sign failed ($LASTEXITCODE)" }

Get-Item "$OutDir\Y700DbgCap.sys" | Select-Object Name, Length | Format-Table -AutoSize
