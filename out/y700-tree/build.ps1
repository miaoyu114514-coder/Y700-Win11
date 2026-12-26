$ErrorActionPreference = 'Stop'
$OutDir = $PSScriptRoot
$Kit = "$HOME\.nuget\y700-wdk-26100\arm\c"
$Linker = 'C:\Program Files\Microsoft Visual Studio\18\Community\VC\Tools\MSVC\14.52.36418\bin\Hostx64\x64\link.exe'
$Inf2Cat = "$Kit\bin\10.0.26100.0\x86\Inf2Cat.exe"
$SignTool = "$Kit\bin\10.0.26100.0\x64\signtool.exe"
$Pfx = (Join-Path $PSScriptRoot "..\..\out\wifi-work\Y700Wifi-Test.pfx")
$SigningPassword = $env:Y700_SIGN_PASSWORD
if (-not $env:Y700_SIGN_PASSWORD) { throw 'Set Y700_SIGN_PASSWORD first' }

# Strip CR from compile.sh
(Get-Content "$OutDir\compile.sh" -Raw) -replace "`r","" | Set-Content "$OutDir\compile.sh" -NoNewline -Encoding ASCII

Push-Location $PSScriptRoot
try { & wsl.exe -d AOSP -- bash ./compile.sh } finally { Pop-Location }
if ($LASTEXITCODE -ne 0) { throw "compile failed ($LASTEXITCODE)" }

$PkgDir = "$OutDir\pkg"
New-Item -ItemType Directory -Force -Path $PkgDir | Out-Null

& $Linker /nologo /machine:arm64 /driver /base:0x1c0000000 /subsystem:native,10.00 /version:10.00 `
  /entry:DriverEntry /nodefaultlib /dynamicbase /nxcompat /tsaware:no /guard:cf /release /opt:ref /opt:icf /incremental:no `
  "/out:$PkgDir\Y700TrEE.sys" "/libpath:$Kit\Lib\10.0.26100.0\km\arm64" `
  "$OutDir\Y700TrEE.obj" bufferoverflowfastfailk.lib ntoskrnl.lib hal.lib libcntpr.lib
if ($LASTEXITCODE -ne 0) { throw "link failed ($LASTEXITCODE)" }

& $SignTool sign /v /fd SHA256 /f $Pfx /p $SigningPassword "$PkgDir\Y700TrEE.sys"
if ($LASTEXITCODE -ne 0) { throw "sign sys failed ($LASTEXITCODE)" }

$inf = @"
[Version]
Signature="`$WINDOWS NT`$"
Class=SYSTEM
ClassGuid={4d36e97d-e325-11ce-bfc1-08002be10318}
Provider=%Mfg%
DriverVer = 12/24/2026,5392.042.0.5
CatalogFile=Y700TrEE.cat
PnpLockDown = 1

[DestinationDirs]
Y700TrEE.Copy = 13

[Manufacturer]
%Mfg%=Standard,NTARM64.10.0...16299

[Standard.NTARM64.10.0...16299]
%Y700TrEE.DeviceDesc%=Y700TrEE_Inst, ACPI\VEN_QCOM&DEV_F10D&SUBSYS_QCOM0000

[Y700TrEE_Inst.NT]
CopyFiles=Y700TrEE.Copy

[Y700TrEE.Copy]
Y700TrEE.sys

[Y700TrEE_Inst.NT.Services]
AddService = Y700TrEE, 0x00000002, Y700TrEE_Service

[Y700TrEE_Service]
DisplayName    = %Y700TrEE.DeviceDesc%
ServiceType    = 1
StartType      = 3
ErrorControl   = 1
ServiceBinary  = %13%\Y700TrEE.sys
LoadOrderGroup = Extended Base

[SourceDisksNames]
1 = "Y700TrEE Disk #1",,,""

[SourceDisksFiles]
Y700TrEE.sys = 1,,

[Strings]
Mfg = "Y700 AuxOS Port"
Y700TrEE.DeviceDesc = "Y700 Gen 4 Clean SM8750 TrEE / PassThrough Driver"
"@

Set-Content -Path "$PkgDir\Y700TrEE.inf" -Value $inf -Encoding ASCII

& $Inf2Cat /driver:$PkgDir /os:10_VB_ARM64
if ($LASTEXITCODE -ne 0) { throw "Inf2Cat failed ($LASTEXITCODE)" }

& $SignTool sign /v /fd SHA256 /f $Pfx /p $SigningPassword "$PkgDir\Y700TrEE.cat"
if ($LASTEXITCODE -ne 0) { throw "sign cat failed ($LASTEXITCODE)" }

Get-ChildItem $PkgDir | Select-Object Name, Length | Format-Table -AutoSize
