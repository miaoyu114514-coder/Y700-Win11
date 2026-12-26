# Local, offline build. Never invokes pnputil, registry changes, boot tools or a device.
$ErrorActionPreference='Stop'
Set-StrictMode -Version Latest
function Confirm-Build([string]$label) {
    if ($LASTEXITCODE -ne 0) {throw "$label failed (exit $LASTEXITCODE)"}
}
$root = (Resolve-Path -LiteralPath "$PSScriptRoot\..\..").Path
$out=Join-Path $root 'out\dsi-work\r3'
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
    [void](New-Item -ItemType Directory -Path "$out\Bright" -Force)
    & python.exe -B display_dsi/r3/build_r3.py
    Confirm-Build 'Panel generation'
    foreach($suite in @('display_dsi/test_dsi.py','display_dsi/r2/test_r2.py','display_dsi/r3/test_r3.py')){
        & python.exe -B $suite
        Confirm-Build $suite
    }
    & powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass -File display_dsi/r3/test_panel.ps1
    Confirm-Build 'Panel install / restore simulation'
    & wsl.exe -d AOSP -u root -- bash ./display_dsi/r3/compile.sh
    Confirm-Build 'ARM64 compile and host tests'
    $bright="$out\Bright"
    Copy-Item -LiteralPath "$PSScriptRoot\bright\Y700AuxBright.inf" -Destination "$bright\Y700AuxBright.inf" -Force
    $flags=@('/nologo','/machine:arm64','/driver','/base:0x1c0000000','/section:.wdfctx,RW','/subsystem:native,10.00',
       '/entry:FxDriverEntry','/nodefaultlib','/dynamicbase','/nxcompat','/tsaware:no','/guard:cf','/release',
       '/opt:ref','/opt:icf','/debug:full','/incremental:no','/stack:0x40000',"/pdb:$out\Y700AuxBright.pdb",
       '/pdbaltpath:%_PDB%',"/out:$bright\Y700AuxBright.sys","/libpath:$kit\Lib\10.0.26100.0\km\arm64",
       "/libpath:$kit\Lib\wdf\kmdf\arm64\1.33","$out\bright.obj",'wdfdriverentry.lib','wdfldr.lib',
       'bufferoverflowfastfailk.lib','ntoskrnl.lib','hal.lib','libcntpr.lib','/integritycheck')
    & $linker @flags
    Confirm-Build 'Brightness link'
    & $infverif /w "$bright\Y700AuxBright.inf"
    Confirm-Build 'Brightness InfVerif'
    Sign-TestImage "$bright\Y700AuxBright.sys"
    & $inf2cat "/driver:$bright" /os:10_VB_ARM64 /uselocaltime
    Confirm-Build 'Brightness Inf2Cat'
    Sign-TestImage "$bright\y700auxbright.cat"
    & wsl.exe -d AOSP -u root -- bash ./display_dsi/r3/check-signatures.sh
    Confirm-Build 'Signature check'
} finally { $secret=$null; Pop-Location }