# Native ARM64 Windows PowerShell. Read-only. No PnP, registry writes or power actions.
$ErrorActionPreference='Stop'
$cc='HKLM:\SYSTEM\CurrentControlSet'
if($env:PROCESSOR_ARCHITECTURE -ne 'ARM64' -or
   (Get-ItemPropertyValue 'HKLM:\HARDWARE\DESCRIPTION\System\BIOS' SystemProductName) -ne 'Lenovo Legion Y700 Gen 4'){
    throw 'Expected a Lenovo Legion Y700 Gen 4 with native ARM64 PowerShell.'
}
$dev="$cc\Enum\ACPI\QCOMF10C\0\Device Parameters"
foreach ($spec in @(
    @('SubsystemLoad\ADSP','MemoryAddress',0x9ee00000),
    @('SubsystemLoad\ADSP','MemoryReservation',0x03a80000),
    @('SubsystemLoad\ADSP','MemoryAlignment',0x00100000),
    @('PilConfig','DoNotReturnMemoryToHLOS',1),
    @('PGCM','BaseAddress',0x9ed80000),@('PGCM','Size',0x03b00000)
)){
    $val=Get-ItemPropertyValue -LiteralPath "$dev\$($spec[0])" -Name $spec[1]
    # The registry provider may return UInt32 while a PS 5.1 hex literal is signed.
    if(('{0:X8}' -f $val) -ne ('{0:X8}' -f $spec[2])){throw "Unexpected $($spec[0]) $($spec[1])"}
}
$signer='CBC37445FFC5300CB64EC07AEFC1DF95592A1B50'
foreach($store in 'Root','TrustedPublisher'){
    if(!(Test-Path -LiteralPath "Cert:\LocalMachine\$store\$signer")){throw "Project signer missing from $store"}
}
$expected=@{
    qcPILC='D75C180BEDE9A0154BDDACA99A1DC333024B1CF35FE86D393878D5F663926095'
    Y700TrEE='809B123F391AC971F46D1372265F5A7ADF6214E7E260DC8C1128492B4E22C902'
    qcsubsys='D5EB8ED4722449B717A1D91E8861329F3C112EC96668DAEC8274A56E73DEE8F3'
    qcPILFC='D9D3113BE62C33E933BEA1986E05ADA5CD37DBFEDDF106716463A4AE21B8D6BA'
}
$identity=@{qcPILC='F10C';Y700TrEE='F10D'}
foreach($svc in $expected.Keys) {
    $file=(Get-ItemPropertyValue -LiteralPath "$cc\Services\$svc" -Name ImagePath) -replace '^\\SystemRoot\\',($env:SystemRoot+'\')
    $sum=(Get-FileHash -LiteralPath $file).Hash
    if ($identity.ContainsKey($svc)) {
        $instance=Get-ItemPropertyValue -LiteralPath "$cc\Enum\ACPI\QCOM$($identity[$svc])\0" -Name Driver
        $info=Get-ItemProperty -LiteralPath "$cc\Control\Class\$instance"
        "$svc $($info.InfPath) $($info.DriverVersion)"
    }
    "$svc $sum"
    if ($sum -ne $expected[$svc]){throw "Not the original tested baseline: $svc"}
}
$fw=@{'adsp.mbn'='5AB50649BCB91B1FF7271FBB0286D7E147DD34BB26687033502348970C05ADC7'
      'adsp_dtb.mbn'='11E29217B1D5DA1D315EAD336D8693A6A0146D0644E1CCB9CB015BAC6890342B'}
foreach($name in $fw.Keys){
    if ((Get-FileHash -LiteralPath "$env:SystemRoot\Y700AuxOS\adsp\$name").Hash -ne $fw[$name]) {throw "Changed firmware: $name"}
}
'Original baseline matches. No changes made.'
