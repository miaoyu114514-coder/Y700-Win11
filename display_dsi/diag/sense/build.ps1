# Build and sign locally. No device access. Reuse the same local signing identity as r3.
$ErrorActionPreference='Stop'
Set-StrictMode -Version Latest
function Confirm-Build([string]$label) {
    if ($LASTEXITCODE -ne 0) {throw "$label failed (exit $LASTEXITCODE)"}
}
$root = (Resolve-Path -LiteralPath "$PSScriptRoot\..\..\..").Path
$out=Join-Path $root 'out\dsi-work\wake-analysis\probe'
$kit="$HOME\.nuget\y700-wdk-26100\arm\c"
$linker='C:\Program Files\Microsoft Visual Studio\18\Community\VC\Tools\MSVC\14.52.36418\bin\Hostx64\x64\link.exe'
$sign="$kit\bin\10.0.26100.0\x64\signtool.exe"
$cert="$root\out\wifi-work\Y700Wifi-Test.cer"
$pfx="$root\out\wifi-work\Y700Wifi-Test.pfx"
$thumb='CBC37445FFC5300CB64EC07AEFC1DF95592A1B50'
if ([Security.Cryptography.X509Certificates.X509Certificate2]::new($cert).Thumbprint -ne $thumb) {throw 'Unexpected project signer'}
$img="$out\Y700PanelSense.sys"
Push-Location $root
try {
    & wsl.exe -d AOSP -- bash ./display_dsi/diag/sense/compile.sh
    Confirm-Build 'Host tests and ARM64 compile'
    $flags=@('/nologo','/machine:arm64','/driver','/base:0x1c0000000','/subsystem:native,10.00',
        '/entry:GsDriverEntry','/nodefaultlib','/dynamicbase','/nxcompat','/tsaware:no','/guard:cf',
        '/release','/opt:ref','/opt:icf','/incremental:no','/integritycheck',
        "/out:$img","/map:$out\Y700PanelSense.map","/libpath:$kit\Lib\10.0.26100.0\km\arm64",
        "$out\PanelSense.obj",'bufferoverflowfastfailk.lib','ntoskrnl.lib','hal.lib','libcntpr.lib')
    & $linker @flags
    Confirm-Build 'Link'
    $secret=$env:Y700_SIGN_PASSWORD
    if(!$secret){throw 'Missing local Y700 signing identity'}
    & $sign sign /q /fd SHA256 /f $pfx /p $secret $img
    Confirm-Build 'Signature'
    $auth=Get-AuthenticodeSignature -LiteralPath $img
    if($auth.SignerCertificate.Thumbprint -ne $thumb){throw 'Unexpected signing certificate'}
    & wsl.exe -d AOSP -- bash ./display_dsi/diag/sense/verify.sh
    Confirm-Build 'Pinned certificate verification'
    & python.exe -B -X utf8 display_dsi/diag/sense/check_image.py
    Confirm-Build 'Image policy'
    (Get-FileHash -LiteralPath $img).Hash
} finally {
    $source=$null
    $secret=$null
    Pop-Location
}
