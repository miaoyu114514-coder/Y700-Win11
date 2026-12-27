# Native ARM64 Windows PowerShell 5.1. No reboots, standby requests or display changes.
[CmdletBinding()]
param(
    [ValidateSet('Check','Install','SelfTest','StartWake','StopWake','Status','ReadTest','ReadWake','Remove')]
    [string]$Action='Check',
    [Parameter(Mandatory=$true)][long]$ExpectedBoot,
    [Parameter(Mandatory=$true)][ValidatePattern('^[0-9a-fA-F]{64}$')][string]$ExpectedHash,
    [string]$TestDigest=""
)
$ErrorActionPreference='Stop'
Set-StrictMode -Version Latest
$ProgressPreference='SilentlyContinue'
$cc='HKLM:\SYSTEM\CurrentControlSet'
$name='Y700PanelPulse'
$reg="SYSTEM\CurrentControlSet\Services\$name"
$svc="HKLM:\$reg"
$source=Join-Path $PSScriptRoot 'Y700PanelPulse.sys'
$dest="$env:windir\System32\drivers\Y700PanelPulse.sys"
$image='\SystemRoot\System32\drivers\Y700PanelPulse.sys'
$thumb='CBC37445FFC5300CB64EC07AEFC1DF95592A1B50'

function Require-Sense($ok,[string]$label) {
    if (-not $ok) {throw $label}
}
function Get-BootId {
    return (Get-WinEvent -FilterHashtable @{LogName='System';ProviderName='Microsoft-Windows-Kernel-General';Id=12} -MaxEvents 1).RecordId
}
function Get-Sha([byte[]]$b) {
    $sha=[Security.Cryptography.SHA256]::Create()
    try {return [BitConverter]::ToString($sha.ComputeHash($b)).Replace('-','')} finally {$sha.Dispose()}
}
function Assert-Identity {
    Require-Sense ($env:PROCESSOR_ARCHITECTURE -eq 'ARM64' -and
        ([BitConverter]::ToString([Security.Cryptography.SHA256]::Create().ComputeHash([Text.Encoding]::UTF8.GetBytes($env:COMPUTERNAME.ToUpperInvariant()))).Replace('-','')) -eq 'A2EBEA82EEC961C2C6F27853F4EE4D8C7B12945C1765CF979A5793F03A8DCBAD' -and $env:windir -eq 'C:\Windows') 'Unexpected OS'
    $bios=Get-ItemProperty 'HKLM:\HARDWARE\DESCRIPTION\System\BIOS'
    Require-Sense ($bios.SystemProductName -ceq 'Lenovo Legion Y700 Gen 4') 'Unexpected model'
    Require-Sense ((Get-BootId) -eq $ExpectedBoot) 'Boot changed'
    $admin=[Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()
    Require-Sense ($admin.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) 'Administrator required'
}
function Assert-Image([string]$path) {
    Require-Sense (-not ((Get-Item -LiteralPath $path).Attributes -band [IO.FileAttributes]::ReparsePoint)) 'Reparse point'
    Require-Sense ((Get-FileHash -LiteralPath $path).Hash -eq $ExpectedHash) 'Image mismatch'
    $a=Get-AuthenticodeSignature -LiteralPath $path
    Require-Sense ($a.Status -eq 'Valid' -and $a.SignerCertificate.Thumbprint -eq $thumb) 'Signature mismatch'
}
function Assert-Exclusive {
    Require-Sense (!(Test-Path -LiteralPath $svc) -and !(Test-Path -LiteralPath $dest)) 'Existing file or service'
}
function Assert-Service {
    Assert-Image $dest
    $k=Get-ItemProperty -LiteralPath $svc
    Require-Sense ($k.Start -eq 3 -and $k.Type -eq 1 -and $k.ImagePath -eq $image) 'Unowned service'
}
function Assert-Installed {
    Assert-Service
    Require-Sense ((Get-Service -Name $name).Status -eq 'Stopped') 'Expected stopped diagnostic'
}
function Assert-Platform {
    $dsdt=Get-ItemPropertyValue -LiteralPath 'HKLM:\HARDWARE\ACPI\DSDT\QCOM__\SM8750__\00008750' -Name '00000000'
    Require-Sense ((Get-Sha $dsdt) -eq '29A5E611E1E996BCF60C5DBE97250721FF0ABBE8BE18EC8A6243B8DE08F8B804') 'DSDT mismatch'
    $gp=Get-ItemPropertyValue -LiteralPath "$cc\Enum\ACPI\QCOM0E0C\0" -Name Service
    Require-Sense ($gp -eq 'qcgpio') 'Unexpected TLMM owner'
    $slot=Get-ItemPropertyValue -LiteralPath "$cc\Enum\ACPI\QCOMF18F\0" -Name Driver
    $xml=Get-ItemPropertyValue -LiteralPath "$cc\Control\Class\$slot\Miniport\DISPLAY\Config" -Name _ROM
    Require-Sense ((Get-Sha ([Text.Encoding]::UTF8.GetBytes($xml))) -eq '16179E5FE67059F6AB5F85D2C678C636C9F3EA331D5C5FEEE87373B3F0DB5FB8') 'r4 changed'
    foreach($n in 'Y700AuxBright','QCDX','qcgpio'){
        Require-Sense ((Get-Service $n).Status -eq 'Running') "Inactive $n"
    }
    $video=@(Get-CimInstance Win32_VideoController | Where-Object {$_.Name -match 'Adreno.*830'})
    Require-Sense ($video.Count -eq 1 -and $video[0].ConfigManagerErrorCode -eq 0 -and
        $video[0].DriverVersion -eq '32.0.141.401' -and $video[0].CurrentHorizontalResolution -eq 1904 -and
        $video[0].CurrentVerticalResolution -eq 3040 -and $video[0].CurrentRefreshRate -eq 120) 'Unexpected GPU state'
    $mon=@(Get-CimInstance -Namespace root/wmi -Class WmiMonitorBrightness | Where-Object {$_.Active})
    Require-Sense ($mon.Count -eq 1 -and $mon[0].CurrentBrightness -gt 0) 'No active internal display'
}
if(-not ('Y700CachedBright' -as [type])){
Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
using Microsoft.Win32.SafeHandles;
public static class Y700CachedBright {
[DllImport("kernel32.dll", CharSet=CharSet.Unicode, SetLastError=true)]
static extern SafeFileHandle CreateFile(string n,uint a,uint f,IntPtr s,uint c,uint t,IntPtr h);
[DllImport("kernel32.dll",SetLastError=true)]
static extern bool DeviceIoControl(SafeFileHandle h,uint ctl,byte[] a,int len,[Out]byte[] b,int sz,out int got,IntPtr ol);
public static byte[] Query(){
 using (var h=CreateFile(@"\\?\ROOT#Y700BRIGHT#0000#{401725ad-a1ce-4ec1-8f65-3fd318700102}",0xc0000000,3,IntPtr.Zero,3,0,IntPtr.Zero)){
 if(h.IsInvalid)throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error());
 byte[] a=new byte[12],b=new byte[92];a[0]=1;int z;
 if(!DeviceIoControl(h,0x22e01c,a,12,b,92,out z,IntPtr.Zero))throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error());
 if(z!=92)throw new Exception("Bright size");return b;}
}
}
"@
}
function Get-LampCache {
    $v=[Y700CachedBright]::Query()
    [pscustomobject]@{
       Version=[BitConverter]::ToUInt32($v,0)
       Result=[BitConverter]::ToUInt32($v,4)
       On=[BitConverter]::ToUInt32($v,8)
       Blank=[BitConverter]::ToUInt32($v,12)
       Level=[BitConverter]::ToUInt32($v,16)
       Percent=[BitConverter]::ToUInt32($v,32)
       SystemBlank=[BitConverter]::ToUInt32($v,40)
       OffCount=[BitConverter]::ToUInt16($v,88)
       OnCount=[BitConverter]::ToUInt16($v,90)
    }
}

function Assert-Light {
    $b=Get-LampCache
    Require-Sense ($b.Version -eq 1 -and $b.On -eq 1 -and !$b.Blank -and !$b.SystemBlank -and
        $b.Result -eq 0 -and $b.Level -gt 0 -and $b.Percent -gt 0) 'Display inactive, dimmed to zero or blanked'
    return $b
}
function Invoke-ServiceTool {
    & "$env:windir\System32\sc.exe" @args
    if($LASTEXITCODE -ne 0) {throw "Service operation failed, status $LASTEXITCODE"}
}

function Read-Pulse([string]$Phase) {
    $key=[Microsoft.Win32.Registry]::LocalMachine.OpenSubKey("$reg\$Phase",$false)
    if(!$key){throw 'Capture missing'}
    try {
        Require-Sense ($key.GetValueNames() -notcontains 'Arm') 'Marker present'
        Require-Sense ($key.GetValueNames() -contains 'Done' -and $key.GetValue('Done') -eq 0) 'Not completed successfully'
        $sz=[int]$key.GetValue('Length')
        Require-Sense ($sz -gt 22592 -and $sz -le 2119744) 'Invalid size'
        $buf=New-Object byte[] $sz
        for($pos=0;$pos -lt $sz;$pos+=32768) {
            $part=$key.GetValue(('Data{0:D2}' -f [int]($pos/32768)))
            Require-Sense ($part -is [byte[]] -and $part.Length -eq [Math]::Min(32768,$sz-$pos)) 'Missing segment'
            [Array]::Copy($part,0,$buf,$pos,$part.Length)
        }
        $mode=if($Phase -eq 'SelfTest'){1}else{2}
        Require-Sense ([BitConverter]::ToUInt32($buf,0) -eq 0x31504c59 -and
            [BitConverter]::ToUInt32($buf,4) -eq $mode -and
            [BitConverter]::ToInt64($buf,8) -eq $key.GetValue('Ready') -and
            [BitConverter]::ToInt64($buf,16) -eq 19200000) 'Wrong report'
        $count=[BitConverter]::ToUInt32($buf,32)
        $states=[BitConverter]::ToUInt32($buf,36)
        $stop=[BitConverter]::ToUInt32($buf,40)
        Require-Sense ($count -gt 0 -and 22592+8*$count -eq $sz -and $states -gt 0 -and $states -le 512) 'Invalid report'
        $file=Join-Path $PSScriptRoot "$Phase.bin"
        $sha=Get-Sha $buf
        if(!(Test-Path -LiteralPath $file)) {
            $stream=[IO.File]::Open($file,[IO.FileMode]::CreateNew,[IO.FileAccess]::Write,[IO.FileShare]::None)
            try {$stream.Write($buf,0,$sz)} finally {$stream.Dispose()}
        }
        Require-Sense ((Get-FileHash -LiteralPath $file).Hash -eq $sha) 'Export mismatch'
        "Report=$Phase Count=$count States=$states Stop=$stop Bytes=$sz SHA=$sha"
    } finally {$key.Dispose()}
}
function Stop-Pulse {
    Assert-Service
    $s=Get-Service -Name $name
    if($s.Status -eq 'Running'){ Invoke-ServiceTool stop $name }
    (Get-Service -Name $name).WaitForStatus('Stopped',[TimeSpan]::FromSeconds(15))
    Assert-Installed
}
function Show-Pulse {
    "$name State=$((Get-Service $name).Status) Start=$((Get-ItemPropertyValue -LiteralPath $svc -Name Start))"
    foreach($phase in 'SelfTest','Wake'){
        if(Test-Path -LiteralPath "$svc\$phase"){
            $k=Get-Item -LiteralPath "$svc\$phase"
            "$phase Arm=$($k.GetValueNames() -contains 'Arm') Ready=$($k.GetValue('Ready')) Done=$($k.GetValue('Done')) Length=$($k.GetValue('Length'))"
        }
    }
}

Assert-Identity
"Action=$Action Boot=$ExpectedBoot Time=$((Get-Date).ToString('o'))"
if($Action -eq 'Status'){ Assert-Service; Show-Pulse; return }
if($Action -eq 'StopWake'){
    Require-Sense (Test-Path -LiteralPath "$svc\Wake") 'No wake capture'
    Stop-Pulse
    Show-Pulse
    Read-Pulse Wake
    "LampAfter="+((Get-LampCache) | ConvertTo-Json -Compress)
    return
}
if($Action -in 'ReadTest','ReadWake'){
    Assert-Installed
    if($Action -eq 'ReadTest'){Read-Pulse SelfTest}else{Read-Pulse Wake}
    return
}
if($Action -eq 'Remove'){
    Assert-Installed
    Invoke-ServiceTool delete $name
    Require-Sense (!(Test-Path $svc)) 'Deletion pending'
    Require-Sense ((Get-FileHash -LiteralPath $dest).Hash -eq $ExpectedHash) 'File changed'
    Remove-Item -LiteralPath $dest
    return
}
if ($Action -eq 'Status'){
    Assert-Installed
    'Stopped=1 Start=3'
    if(Test-Path -LiteralPath "$svc\OneShot"){
        $k=Get-Item -LiteralPath "$svc\OneShot"
        "Armed="+($k.GetValueNames() -contains 'Arm')
        if($k.GetValueNames() -contains 'Report'){Publish-Result}
    }
    return
}
Assert-Platform
Require-Sense ((Get-Service Y700PanelSense).Status -eq 'Stopped') 'Different TLMM probe active'
Require-Sense ((Get-FileHash -LiteralPath "$env:windir\System32\DriverStore\FileRepository\qcgpio8750.inf_arm64_b2e1bd5cc5f44098\qcgpio.sys").Hash -eq '729828D97D0A57E90466CD6116EB86D6B88681B1888CAE9BEF2F10EA700296A9') 'TLMM driver changed'
Require-Sense ((Get-FileHash -LiteralPath "$env:windir\System32\DriverStore\FileRepository\qcdx8750.inf_arm64_942a22ee4fb54de2\qcdxkm8750.sys").Hash -eq '5949E773DB2D1C6D43F15D05B6B8C76002FB4088A28F7271D0E49726517B2229') 'KMD changed'
if ($Action -in @('Check','Install')){
    Assert-Exclusive
    Assert-Image $source
    "SignedImage=$ExpectedHash"
    "Lamp="+((Assert-Light) | ConvertTo-Json -Compress)
    if($Action -eq 'Check'){return}
    [IO.File]::Copy($source,$dest,$false)
    try {
        Assert-Image $dest
        Invoke-ServiceTool create $name type= kernel start= demand error= normal binPath= $image
    } catch {
        if(!(Test-Path $svc) -and (Get-FileHash -LiteralPath $dest).Hash -eq $ExpectedHash){
            Remove-Item -LiteralPath $dest
        }
        throw
    }
    Assert-Installed
    "Registered=1 Start=3 Stopped=1"
    return
}
Require-Sense ($Action -in 'SelfTest','StartWake') 'No start requested'
Assert-Installed
$isTest=$Action -eq 'SelfTest'
$phase=if($isTest){'SelfTest'}else{'Wake'}
Require-Sense (!(Test-Path -LiteralPath "$svc\Wake") -and !(Test-Path -LiteralPath "$svc\$phase")) 'Refusing duplicate start'
Require-Sense (!(Test-Path -LiteralPath (Join-Path $PSScriptRoot "$phase.bin"))) 'Recording exists'
if(!$isTest){
    Read-Pulse SelfTest
    Require-Sense ($TestDigest -match '^[A-Fa-f0-9]{64}$' -and
        (Get-FileHash -LiteralPath (Join-Path $PSScriptRoot 'SelfTest.bin')).Hash -eq $TestDigest) 'Check the exact self-test first'
}
$b=Assert-Light
"Before="+($b | ConvertTo-Json -Compress)
$base=[Microsoft.Win32.Registry]::LocalMachine.OpenSubKey($reg,$true)
$key=$null
$running=$false
try {
    $key=$base.CreateSubKey($phase,[Microsoft.Win32.RegistryKeyPermissionCheck]::ReadWriteSubTree,
        [Microsoft.Win32.RegistryOptions]::Volatile)
    Require-Sense ($key.GetValueNames().Count -eq 0) 'Capture exists'
    $ticket=[DateTime]::UtcNow.ToFileTimeUtc()
    $key.SetValue('Arm',$ticket,[Microsoft.Win32.RegistryValueKind]::QWord)
    Invoke-ServiceTool start $name
    $running=$true
    $clock=[Diagnostics.Stopwatch]::StartNew()
    while($null -eq $key.GetValue('Ready') -and $null -eq $key.GetValue('Done') -and $clock.ElapsedMilliseconds -lt 4000){
        Start-Sleep -Milliseconds 40
    }
    Require-Sense ($key.GetValue('Ready') -eq $ticket -and $key.GetValueNames() -notcontains 'Arm') 'Worker did not start'
    if($isTest) {
        while($null -eq $key.GetValue('Done') -and $clock.ElapsedMilliseconds -lt 8500){Start-Sleep -Milliseconds 80}
        Stop-Pulse
        $running=$false
        Read-Pulse SelfTest
        $a=Assert-Light
        "After="+($a | ConvertTo-Json -Compress)
        Require-Sense ($a.OnCount -eq $b.OnCount -and $a.OffCount -eq $b.OffCount) 'Display transition during test'
    } else {
        Require-Sense ($null -eq $key.GetValue('Done')) 'Worker already finished'
        "WakeReady=$ticket DeadlineUTC=$([DateTime]::FromFileTimeUtc($ticket).AddSeconds(240).ToString('o'))"
    }
    Show-Pulse
} catch {
    if($running){Stop-Pulse}
    throw
} finally {
    if($key){try{$key.DeleteValue('Arm',$false)}finally{$key.Dispose()}}
    $base.Dispose()
}
