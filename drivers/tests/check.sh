#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
work=out/drivers-work
q=${Y700_TEST_TOOLS:-/root/.cache/y700-tools/usr}
for f in "$work"/stage/{Touch/*.{sys,cat},Backlight/*.{sys,cat},Y700Ctl.exe}; do
    "$q/bin/osslsigncode" verify -CAfile "$work/test.pem" -in "$f" > "$work/$(basename "$f").verify.log"
    grep -Fq 'Signature verification: ok' "$work/$(basename "$f").verify.log"
    printf 'PASS signed %s\n' "$f"
done
python3 - <<'PY'
from pathlib import Path
from struct import unpack_from as unpack
import subprocess
work=Path('out/drivers-work'); dest=work/'stage'
for path,subsys in [('Touch/Y700Touch.sys',1),('Backlight/Y700Backlight.sys',1),('Boot/Y7Drivers.efi',10),('Y700Ctl.exe',3),('Y700Check.exe',2)]:
    p=dest/path; b=p.read_bytes(); hdr=unpack('<I',b,60)[0]; opt=hdr+24
    assert b[hdr:hdr+4]==b'PE\0\0' and unpack('<H',b,hdr+4)[0]==0xaa64 and unpack('<H',b,opt)[0]==0x20b
    assert unpack('<H',b,opt+68)[0]==subsys
    imports=subprocess.check_output(['llvm-readobj','--coff-imports',str(p)]).decode()
    if subsys==2:
        assert b'requireAdministrator' in b
        assert all(fn not in imports for fn in ['CreateProcess','ShellExecute','RegSetValue','CertAdd','SetupCopyOEMInf'])
        assert 'CM_Get_Device_ID_ListW' in imports and 'SetupGetInfPublishedNameW' in imports
    if subsys==1:
        assert unpack('<H',b,opt+70)[0]&0x4140==0x4140
        assert 'WDFLDR.SYS' in imports and 'MmMapIoSpaceEx' in imports and 'ntoskrnl.exe' in imports
        assert unpack('<I',b,opt+112+5*8)[0]!=0
        assert b'.impcall' not in b
    if subsys==10:
        assert (work/'Y700.aml').read_bytes() in b and r'\EFI\Boot\UsbHostBoot.efi'.encode('utf-16le') in b
        assert 'Import {' not in imports
    (work/(p.name+'.imports')).write_text(imports)
    print('PASS ARM64',path)
PY
