param([string]$Name=('Y700-P0-P1-'+(Get-Date -Format 'yyyyMMdd-HHmmss')),[string]$PeSource='')
$ErrorActionPreference='Stop'
Push-Location "$PSScriptRoot\.."
try {
    function Invoke-Y700Linux([string]$Script) {
        & wsl.exe -d AOSP -- bash $Script
        if($LASTEXITCODE) { throw "$Script failed" }
    }
    Invoke-Y700Linux 'drivers/build/compile.sh'
    & "$PSScriptRoot\build\link.ps1"
    Invoke-Y700Linux 'drivers/build/efi.sh'
    Invoke-Y700Linux 'drivers/tests/core.sh'
    Invoke-Y700Linux 'drivers/tests/efi.sh'
    & python -B drivers/build/sign.py
    if ($LASTEXITCODE) { throw 'Signing failed' }
    Invoke-Y700Linux 'drivers/build/diagnostic.sh'
    Invoke-Y700Linux 'drivers/tests/check.sh'
    if($PeSource) {
        foreach ($mode in 'original','ssdt') {
            & wsl.exe -d AOSP -- env "Y700_QEMU_PE=$PeSource" "Y700_VM_MODE=$mode" bash drivers/tests/pe.sh
            if ($LASTEXITCODE) { throw "PE VM test failed ($mode)" }
        }
    }
    & python -B drivers/build/package.py $Name
    if ($LASTEXITCODE) { throw 'Packaging failed' }
} finally { Pop-Location }
