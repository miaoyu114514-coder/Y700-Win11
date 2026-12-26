# Local, offline build. Never invokes pnputil, registry changes, boot tools or a device.
$ErrorActionPreference='Stop'
Set-StrictMode -Version Latest
function Confirm-Build([string]$label) {
    if ($LASTEXITCODE -ne 0) {throw "$label failed (exit $LASTEXITCODE)"}
}
$root = (Resolve-Path -LiteralPath "$PSScriptRoot\..\..").Path
$out=Join-Path $root 'out\adsp-work\TrEE-0008'
$kit="$HOME\.nuget\y700-wdk-26100\arm\c"
$linker='C:\Program Files\Microsoft Visual Studio\18\Community\VC\Tools\MSVC\14.52.36418\bin\Hostx64\x64\link.exe'
$inf2cat="$kit\bin\10.0.26100.0\x86\Inf2Cat.exe"
$infverif="$HOME\.nuget\y700-wdk-26100\host\c\tools\10.0.26100.0\x64\infverif.exe"
$sign="$kit\bin\10.0.26100.0\x64\signtool.exe"
$cert="$root\out\wifi-work\Y700Wifi-Test.cer"
$pfx="$root\out\wifi-work\Y700Wifi-Test.pfx"
$thumb='CBC37445FFC5300CB64EC07AEFC1DF95592A1B50'
if ([Security.Cryptography.X509Certificates.X509Certificate2]::new($cert).Thumbprint -ne $thumb) { throw 'Unexpected project signer' }
# Use the project's existing local test identity. Do not copy or print signing credentials.
$secret=$env:Y700_SIGN_PASSWORD
if(!$secret){throw 'Missing Y700_SIGN_PASSWORD'}
function Sign-TestImage([string]$file) {
    & $sign sign /q /fd SHA256 /f $pfx /p $secret $file
    Confirm-Build "Signing $file"
    $a=Get-AuthenticodeSignature -LiteralPath $file
    if($a.SignerCertificate.Thumbprint -ne $thumb){throw 'Signer mismatch'}
    Write-Output "$file local Authenticode: $($a.Status)"
}
Push-Location $root
try {
    [void](New-Item -Path $out -ItemType Directory -Force)
    $header=Join-Path $kit 'Include\10.0.26100.0\um\newdev.h'
    if (-not (Select-String -LiteralPath $header -Pattern 'DIIRFLAG_INSTALL_AS_SET\s+0x00000040')) {throw 'Unexpected WDK'}
    & python.exe -B adsp/tree8/generate.py
    Confirm-Build 'Source generation'
    & wsl.exe -d AOSP -u root -- bash ./adsp/tree8/compile.sh
    Confirm-Build 'ARM64 compile and paired host tests'
    & python.exe -B adsp/tree8/validate.py
    Confirm-Build 'Trace validation'
    $tree="$out\driver"
    if (Get-ChildItem $tree -Force | Where-Object {$_.Name -notin @('Y700TrEE.inf','Y700TrEE.cat','Y700TrEE.sys')}) {throw 'Unexpected build input'}
    & $linker /nologo /machine:arm64 /driver /base:0x1c0000000 /subsystem:native,10.00 /version:10.00 /entry:DriverEntry /nodefaultlib /dynamicbase /nxcompat /tsaware:no /guard:cf /release /opt:ref /opt:icf /incremental:no "/out:$tree\Y700TrEE.sys" "/libpath:$kit\Lib\10.0.26100.0\km\arm64" "$out\Y700TrEE.obj" bufferoverflowfastfailk.lib ntoskrnl.lib hal.lib libcntpr.lib
    Confirm-Build 'Link'
    & $infverif /w "$tree\Y700TrEE.inf"
    Confirm-Build 'InfVerif'
    Sign-TestImage "$tree\Y700TrEE.sys"
    & $inf2cat "/driver:$tree" /os:10_VB_ARM64 /uselocaltime
    Confirm-Build 'Inf2Cat'
    Sign-TestImage "$tree\Y700TrEE.cat"
    & wsl.exe -d AOSP -u root -- bash ./adsp/tree8/verify.sh
    Confirm-Build 'Embedded and catalog signatures'
    & python.exe -B adsp/tree8/validate.py --release
    Confirm-Build 'Release'
} finally { $secret=$null; Pop-Location }
