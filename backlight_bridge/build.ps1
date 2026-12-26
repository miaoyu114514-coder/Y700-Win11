param(
    [string]$Kit = "$HOME\.nuget\y700-wdk-26100\arm\c",
    [string]$Linker = 'C:\Program Files\Microsoft Visual Studio\18\Community\VC\Tools\MSVC\14.52.36418\bin\Hostx64\x64\link.exe',
    [string]$SignTool = "$HOME\.nuget\y700-wdk-26100\arm\c\bin\10.0.26100.0\x64\signtool.exe",
    [string]$Pfx = (Join-Path $PSScriptRoot "..\out\wifi-work\Y700Wifi-Test.pfx"),
    [string]$PfxPass = $env:Y700_SIGN_PASSWORD
)
$ErrorActionPreference = 'Stop'
$Root = (Resolve-Path "$PSScriptRoot\..").Path
$Work = Join-Path $Root 'out\bright-work'
New-Item -ItemType Directory -Force -Path "$Work\symbols" | Out-Null

Write-Host "[1/3] Compiling Y700MonBright.c in WSL AOSP..."
wsl -d AOSP bash -lc "sed -i 's/\r$//' /mnt/l/Y700_Win11/backlight_bridge/compile.sh && bash /mnt/l/Y700_Win11/backlight_bridge/compile.sh"
if ($LASTEXITCODE -ne 0) { throw "WSL compile failed ($LASTEXITCODE)" }

Write-Host "[2/3] Linking Y700MonBright.sys (ARM64 KMDF 1.33)..."
$SysOut = Join-Path $Work 'Y700MonBright.sys'
& $Linker /nologo /machine:arm64 /driver /base:0x1c0000000 /section:.wdfctx,RW `
    /subsystem:native,10.00 /version:10.00 /entry:FxDriverEntry /nodefaultlib `
    /dynamicbase /nxcompat /tsaware:no /guard:cf /integritycheck /release /opt:ref /opt:icf `
    /debug:full /incremental:no /stack:0x40000 `
    "/pdb:$Work\symbols\Y700MonBright.pdb" '/pdbaltpath:%_PDB%' `
    "/out:$SysOut" `
    "/libpath:$Kit\Lib\10.0.26100.0\km\arm64" `
    "/libpath:$Kit\Lib\wdf\kmdf\arm64\1.33" `
    "$Work\Y700MonBright.obj" `
    wdfdriverentry.lib wdfldr.lib bufferoverflowfastfailk.lib ntoskrnl.lib hal.lib libcntpr.lib
if ($LASTEXITCODE -ne 0) { throw "Link failed ($LASTEXITCODE)" }

Write-Host "[3/3] Signing Y700MonBright.sys..."
if (-not (Test-Path $SignTool)) {
    $SignTool = (Get-ChildItem -Path "C:\Program Files (x86)\Windows Kits\10\bin" -Recurse -Filter signtool.exe | Where-Object { $_.FullName -match '\\x64\\' } | Select-Object -First 1).FullName
}
& $SignTool sign /fd SHA256 /f $Pfx /p $PfxPass $SysOut
if ($LASTEXITCODE -ne 0) { throw "Sign failed ($LASTEXITCODE)" }

Get-Item $SysOut | Format-List Name, Length, LastWriteTime
Write-Host "BUILD + SIGN OK: $SysOut"
