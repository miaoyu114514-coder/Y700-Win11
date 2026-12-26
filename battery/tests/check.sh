#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
q=${Y700_TEST_TOOLS:-/root/.cache/y700-tools/usr}
w=out/battery-work
for f in "$w/stage"/{Battery/*.sys,Battery/*.cat,Y700BatteryCheck.exe}; do
    "$q/bin/osslsigncode" verify -CAfile "$w/test.pem" -in "$f" > "$w/$(basename "$f").verify.log"
    grep -q 'Signature verification: ok' "$w/$(basename "$f").verify.log"
    echo "PASS signature: $f"
done
python3 - <<'PY'
import struct,subprocess
from pathlib import Path
w=Path('out/battery-work')
for file,sub in [('Battery/Y700Battery.sys',1),('Y700BatteryCheck.exe',2),('Boot/Y7Battery.efi',10)]:
    path=w/'stage'/file
    data=path.read_bytes()
    at=struct.unpack_from('<I',data,60)[0]
    assert data[at:at+6]==b'PE\0\0\x64\xaa'
    assert struct.unpack_from('<H',data,at+92)[0]==sub
    imp=subprocess.check_output(['llvm-readobj','--coff-imports',str(path)]).decode()
    if sub==1:
        assert struct.unpack_from('<H',data,at+94)[0]&0x4140==0x4140
        for fn in ['BatteryClassInitializeDevice','BatteryClassStatusNotify','BatteryClassIoctl','WDFLDR.SYS','MmMapIoSpaceEx']:
            assert fn in imp
        assert b'PMIC_RTR_ADSP_APPS' in data
    elif sub==10:
        assert (w/'board.aml').read_bytes() in data and 'Import {' not in imp
    else:
        assert 'GetSystemPowerStatus' in imp and 'CreateProcess' not in imp
    print('PASS ARM64',file)
PY
