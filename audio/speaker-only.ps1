param([Parameter(Mandatory=$true)][string]$Label)
if($Label -notmatch '^[A-Za-z0-9_-]+$'){throw 'Invalid version name'}
$script=@'
Set-Location C:\Y700Audio\@LABEL@
pnputil.exe /add-driver .\Speaker\Y700Speaker.inf /install
Start-Sleep -Seconds 2
pnputil.exe /enum-devices /deviceid ROOT\Y700AUDIO /resources
Get-PnpDevice -PresentOnly | Where-Object Class -in 'MEDIA','AudioEndpoint' | Format-Table Status,Class,FriendlyName,InstanceId | Out-String -Width 200
reg.exe query HKLM\SYSTEM\CurrentControlSet\Services\Y700Speaker\Parameters
'@
& "$PSScriptRoot\remote.ps1" -Log "install-$Label" -Script $script.Replace('@LABEL@',$Label)
