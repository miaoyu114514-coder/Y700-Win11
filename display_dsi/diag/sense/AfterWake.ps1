# One manual r4 wake check, same boot as the paired baseline. No power request or trigger.
[CmdletBinding()]
param([switch]$SampleAfterWake,[long]$LastPreSleep=0)
$ErrorActionPreference='Stop'
Set-StrictMode -Version Latest
$probe=Join-Path $PSScriptRoot 'Probe.ps1'
if ((Get-FileHash -LiteralPath $probe).Hash -ne '2E27521E817086DA5CA7B15B9143BB4B446358EDD4FEEA08ABC7FB21C71D4975'){throw 'Unexpected base script'}
# Import the verified read-only status checks without running the baseline action.
. $probe -Action Status -ExpectedBoot 12734 -ExpectedHash '369F7B9CE54260B8301E489DCAFFB3FB787852DA5DEDBF375A29E67D11315B56' | Out-Null
Assert-Identity
Assert-Installed
Assert-Platform
$oldHash='B5F6C435363B45115FF3CB6979BF578FF1C74854C0625C24A40C052756D3CF75'
$key=[Microsoft.Win32.Registry]::LocalMachine.OpenSubKey("$reg\OneShot",[bool]$SampleAfterWake)
if(!$key){throw 'No baseline from this boot'}
try {
    $old=$key.GetValue('Report')
    Require-Sense ((Get-Sha $old) -eq $oldHash) 'Baseline changed, no repeat'
    foreach ($item in 'Arm','ScreenOnBaseline','WakeAttempt') {
        Require-Sense ($key.GetValueNames() -notcontains $item) 'Capture pending or already consumed'
    }
    $b=Assert-Light
    "Before="+($b | ConvertTo-Json -Compress)
    "BootID=$ExpectedBoot Stopped=1 Armed=False Original=$oldHash"
    if(!$SampleAfterWake) {
        Require-Sense ($b.OffCount -eq 0 -and $b.OnCount -eq 0) 'Unexpected earlier display change'
        'Preflight=OK'
        return
    }
    Require-Sense ($LastPreSleep -ge 12912) 'Missing trace event marker'
    $filter="*[System[Provider[@Name='Microsoft-Windows-Kernel-Power'] and EventRecordID>$LastPreSleep and (EventID=506 or EventID=507)]]"
    $ev=@(Get-WinEvent -LogName System -FilterXPath $filter -MaxEvents 3 -ErrorAction SilentlyContinue)
    Require-Sense ($ev.Count -eq 2 -and $ev[1].Id -eq 506 -and $ev[0].Id -eq 507 -and $ev[0].RecordId -gt $ev[1].RecordId) 'Expected exactly one completed standby'
    Require-Sense ($b.OffCount -gt 0 -and $b.OnCount -gt 0) 'Missing display state cycle'
    "Sleep=$($ev[1].RecordId) $($ev[1].TimeCreated.ToString('o')) Wake=$($ev[0].RecordId) $($ev[0].TimeCreated.ToString('o'))"
    # The driver reuses its volatile output slot. Preserve the verified baseline first.
    $key.SetValue('ScreenOnBaseline',$old,[Microsoft.Win32.RegistryValueKind]::Binary)
    Require-Sense ((Get-Sha ($key.GetValue('ScreenOnBaseline'))) -eq $oldHash) 'No backup'
    $key.SetValue('WakeAttempt',[long]$ev[0].RecordId,[Microsoft.Win32.RegistryValueKind]::QWord)
    $tick=[DateTime]::UtcNow.ToFileTimeUtc()
    try {
        $key.SetValue('Arm',$tick,[Microsoft.Win32.RegistryValueKind]::QWord)
        Invoke-ServiceTool start $name
    } finally {
        try {$key.DeleteValue('Arm',$false)} finally {
            if((Get-Service -Name $name).Status -eq 'Running'){Invoke-ServiceTool stop $name}
        }
    }
    $raw=$key.GetValue('Report')
    Require-Sense ($raw.Length -eq 216 -and [BitConverter]::ToInt64($raw,8) -eq $tick) 'Old report'
    Require-Sense ($key.GetValueNames() -notcontains 'Arm') 'Stale marker'
    Publish-Result
    $after=Assert-Light
    "After="+($after | ConvertTo-Json -Compress)
    Require-Sense ($b.OffCount -eq $after.OffCount -and $b.OnCount -eq $after.OnCount) 'Transition during sampling'
    Assert-Installed
    Assert-Identity
    "Verified=1 Stopped=1 Start=3 Armed=False Boot=$ExpectedBoot"
} finally {$key.Dispose()}
