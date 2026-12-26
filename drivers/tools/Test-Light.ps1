# Deliberately separate from driver setup. Only a small, temporary brightness change.
#Requires -RunAsAdministrator
$ErrorActionPreference='Stop'
$tool=Join-Path $PSScriptRoot 'Y700Ctl.exe'
function Invoke-Y700Lamp([string[]]$Command) {
    $output=& $tool light @Command
    $rc=$LASTEXITCODE
    $output | ForEach-Object { Write-Host $_ }
    if ($rc -ne 0) { throw "Lamp operation failed ($rc)" }
    $text=$output -join "`n"
    if ($text -notmatch 'result=ok id=07 previous=\d+ level=(\d+)') { throw 'Unknown lamp response' }
    return [int]$Matches[1]
}
$initial=Invoke-Y700Lamp @('probe')
if ($initial -lt 10 -or $initial -gt 4095) { throw 'Cannot guarantee a valid initial level' }
$next=if ($initial -le 3895) { $initial+200 } else { $initial-200 }
Write-Host "Testing level $next for 3 seconds, then restoring $initial. Keep this window open."
try {
    $observed=Invoke-Y700Lamp @('set',"$next")
    if ($observed -ne $next) { throw 'Unexpected level' }
    Start-Sleep -Seconds 3
} finally {
    $restored=Invoke-Y700Lamp @('set',"$initial")
    if ($restored -ne $initial) { throw 'Restoration not confirmed' }
    Write-Host "Restored $initial."
}
