$ErrorActionPreference='Stop'
$bios=Get-ItemProperty 'HKLM:\HARDWARE\DESCRIPTION\System\BIOS'
if($bios.SystemProductName -ne 'Lenovo Legion Y700 Gen 4'){throw 'Wrong board'}
$cc='HKLM:\SYSTEM\CurrentControlSet'
$boot=(Get-WinEvent -FilterHashtable @{LogName='System';ProviderName='Microsoft-Windows-Kernel-General';Id=12} -MaxEvents 1)
"Boot=$($boot.RecordId) At=$([DateTime]::Now.ToString('o'))"
foreach($name in 'qcspmi','qcspmi8750','qcpmgpio','qcpmic','Y700Bt','Y700Keys','Y7Btwake','Y7Pon','qcuart','qcgpio'){
 $path=Get-Item -LiteralPath "$cc\Services\$name" -ErrorAction SilentlyContinue
 if(!$path){continue}
 $f=$path.GetValue('ImagePath','',1) -replace '^\\SystemRoot','C:\Windows' -replace '^system32\\','C:\Windows\System32\'
 $hash=if(Test-Path -LiteralPath $f){(Get-FileHash -LiteralPath $f).Hash}else{'missing'}
 "$name $((Get-Service -Name $name -ErrorAction SilentlyContinue).Status) Start=$($path.GetValue('Start')) SHA256=$hash"
}
Get-PnpDevice -PresentOnly|Where-Object {$_.InstanceId -match '^(ACPI\\(QCOMF10[12]|QCOMF112|QCOM0E0C|QCOMF18C|ACPI0011|Y7WK000[12])\\|ROOT\\Y700(BT|Keys)\\|Y7WB\\)' } |ForEach-Object {
 "$($_.InstanceId) $($_.Service) code=$($_.ConfigManagerErrorCode)"
}
Get-CimInstance Win32_IRQResource | Where-Object {$_.IRQNumber -in 493,592,778}|ForEach-Object {"IRQ=$($_.IRQNumber) $($_.Status) $($_.Name)"}
"FirmwareFiles=$(@(Get-ChildItem C:\Y700Bt\fw -File -ErrorAction SilentlyContinue).Count)"
$g=Get-Item -LiteralPath 'HKLM:\HARDWARE\Y700WakeW1' -ErrorAction SilentlyContinue
if($g){foreach($x in 'Power','PowerPassed','Bluetooth','BluetoothPassed'){"$x=$($g.GetValue($x,0))"}}
Get-PnpDevice -Class Mouse -PresentOnly -ErrorAction SilentlyContinue|ForEach-Object {"Mouse $($_.Service) $($_.Status)"}
foreach($n in 'Y7Btwake','Y7Pon','Y700Keys'){
 $p=Get-Item -LiteralPath "$cc\Services\$n\Parameters" -ErrorAction SilentlyContinue
 if($p){foreach($s in $p.GetValueNames()){if($s -match '^Wk'){"$n $s=$($p.GetValue($s))"}}}
}
