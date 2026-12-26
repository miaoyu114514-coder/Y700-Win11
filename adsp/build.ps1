# Local, offline build. Never invokes pnputil, registry changes, boot tools or a device.
$ErrorActionPreference='Stop'
Set-StrictMode -Version Latest
function Confirm-Build([string]$label) {
    if ($LASTEXITCODE -ne 0) {throw "$label failed (exit $LASTEXITCODE)"}
}
$root = (Resolve-Path -LiteralPath "$PSScriptRoot\..").Path
$out=Join-Path $root 'out\adsp-work'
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
    & python.exe -B adsp/instrument.py
    Confirm-Build 'Diagnostic generation'
    & wsl.exe -d AOSP -u root -- bash ./adsp/compile.sh
    Confirm-Build 'ARM64 compile and host tests'
    & python.exe -B adsp/package.py
    Confirm-Build 'PIL guard'
    $tree="$out\TrEE-diagnostic"
    $pil="$out\PIL-guard"
    & $linker /nologo /machine:arm64 /driver /base:0x1c0000000 /subsystem:native,10.00 /version:10.00 /entry:DriverEntry /nodefaultlib /dynamicbase /nxcompat /tsaware:no /guard:cf /release /opt:ref /opt:icf /incremental:no "/out:$tree\Y700TrEE.sys" "/libpath:$kit\Lib\10.0.26100.0\km\arm64" "$out\Y700TrEE.obj" bufferoverflowfastfailk.lib ntoskrnl.lib hal.lib libcntpr.lib
    Confirm-Build 'TrEE link'
    foreach ($item in @(@($pil,'qcpil'),@($tree,'Y700TrEE'))) {
        $dir=$item[0];$name=$item[1]
        & $infverif /w "$dir\$name.inf"
        Confirm-Build "InfVerif $name"
        Sign-TestImage "$dir\$name.sys"
        & $inf2cat "/driver:$dir" /os:10_VB_ARM64 /uselocaltime
        Confirm-Build "Catalog $name"
        Sign-TestImage "$dir\$name.cat"
    }
    & python.exe -B adsp/package.py verify
    Confirm-Build 'PIL image verification'
    & python.exe -B adsp/replay.py
    Confirm-Build 'PIL replay'
    & wsl.exe -d AOSP -u root -- bash ./adsp/verify-signatures.sh
    Confirm-Build 'Verify the signed files with the project certificate'
    & python.exe -B adsp/release.py
    Confirm-Build 'Release test packages'
} finally { $secret=$null; Pop-Location }
