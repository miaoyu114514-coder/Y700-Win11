# Build and sign locally. No device access. Reuse the same local signing identity as r3.
$ErrorActionPreference='Stop'
Set-StrictMode -Version Latest
function Confirm-Build([string]$label) {
    if ($LASTEXITCODE -ne 0) {throw "$label failed (exit $LASTEXITCODE)"}
}
$root = (Resolve-Path -LiteralPath "$PSScriptRoot\..\..").Path
$out=Join-Path $root 'out\dsi-work\r5\build'
$kit="$HOME\.nuget\y700-wdk-26100\arm\c"
$linker='C:\Program Files\Microsoft Visual Studio\18\Community\VC\Tools\MSVC\14.52.36418\bin\Hostx64\x64\link.exe'
$sign="$kit\bin\10.0.26100.0\x64\signtool.exe"
$cert="$root\out\wifi-work\Y700Wifi-Test.cer"
$pfx="$root\out\wifi-work\Y700Wifi-Test.pfx"
$thumb='CBC37445FFC5300CB64EC07AEFC1DF95592A1B50'
if ([Security.Cryptography.X509Certificates.X509Certificate2]::new($cert).Thumbprint -ne $thumb) {throw 'Unexpected project signer'}
Push-Location $root
try {
    & wsl.exe -d AOSP -- bash ./display_dsi/r5/compile.sh
    Confirm-Build 'ARM64 objects'
    & $linker /nologo /machine:arm64 /entry:Entry /nodefaultlib /incremental:no /opt:ref /opt:icf /dynamicbase /highentropyva /subsystem:windows,10.00 /release /nxcompat /guard:cf "/libpath:$kit\um\arm64" "/map:$out\Epoch.map" "/out:$out\Y700R5Epoch.exe" "$out\Epoch.obj" kernel32.lib advapi32.lib wevtapi.lib BufferOverflowU.lib
    Confirm-Build 'Link LocalService companion'
    & python.exe -B -X utf8 display_dsi/r5/link401.py
    Confirm-Build 'Static panel extension'
    & python.exe -B -X utf8 display_dsi/r5/replay.py
    Confirm-Build 'Unsigned ARM64 replay'
    & python.exe -B -X utf8 display_dsi/r5/test_epoch.py
    Confirm-Build 'Unsigned combined replay'
    $secret=$env:Y700_SIGN_PASSWORD
    if(!$secret){throw 'Missing local Y700 signing identity'}
    foreach ($img in @("$out\qcdxkm8750.sys","$out\Y700R5Epoch.exe")) {
        & $sign sign /q /fd SHA256 /f $pfx /p $secret $img
        Confirm-Build 'Signature'
        $auth=Get-AuthenticodeSignature -LiteralPath $img
        if($auth.SignerCertificate.Thumbprint -ne $thumb){throw 'Unexpected signing certificate'}
    }
    $secret=$null
    & wsl.exe -d AOSP -- bash ./display_dsi/r5/verify.sh
    Confirm-Build 'Pinned certificate verification'
    foreach($name in 'audit','replay','test_epoch') {
        & python.exe -B -X utf8 "display_dsi/r5/$name.py"
        Confirm-Build $name
    }
} finally {
    $source=$null
    $secret=$null
    Pop-Location
}
