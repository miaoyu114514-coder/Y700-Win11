#!/usr/bin/env bash
set -eu -o pipefail
cd "$(dirname "$0")/.."
w=out/battery-work
mde=${Y700_MDE:-/root/y700-fw-build/Mu_Basecore/MdePkg/Include}
python3 - <<'PY'
from pathlib import Path
w=Path('out/battery-work')
s=Path('drivers/uefi/Y700.asl').read_text().rstrip()
assert s.endswith('    }\n}') and 'BT00' not in s
(w/'board.asl').write_text(s[:-7]+Path('battery/BT00.asl').read_text().rstrip()+'\n    }\n}\n')
launch=Path('drivers/uefi/Launch.c').read_text()
assert 'TP00 + BL00 + WF00' in launch
(w/'Launch.c').write_text(launch.replace('TP00 + BL00 + WF00','TP00 + BL00 + WF00 + BT00'))
PY
iasl -we -p "$w/base" drivers/uefi/Y700.asl
iasl -we -p "$w/board" "$w/board.asl"
python3 - <<'PY'
from pathlib import Path
import struct
w=Path('out/battery-work')
base=(w/'base.aml').read_bytes()
b=(w/'board.aml').read_bytes()
assert b[:4]==b'SSDT' and len(b)==struct.unpack_from('<I',b,4)[0] and sum(b)%256==0
assert b[b.index(b'TP00'):b.index(b'TP00')+len(base)-base.index(b'TP00')]==base[base.index(b'TP00'):]
for x in [b'TP00',b'BL00',b'WF00',b'BT00',b'YLEN7001',b'YLEN7002',b'YLEN7003',b'YLEN7004']:
    assert b.count(x)==1
regions=[]
for i in range(len(b)):
    if b[i:i+4]!=b'\x86\x09\x00\x01':continue
    start,length=struct.unpack_from('<II',b,i+4)
    assert length>0 and all(start+n<=x or x+y<=start for x,y in regions for n in [length])
    regions.append((start,length))
assert regions[-3:]==[(0x81d00000,0x200000),(0x406000,4096),(0x1f43000,4096)]
(w/'ssdt.inc').write_text('static const UINT8 ssdt[]={'+','.join(map(str,b))+'};\n')
print('PASS preserved TP00 BL00 WF00, added BT00. Non-overlapping regions:',len(regions))
PY
acpiexec -b 'evaluate _SB.TP00._HID; evaluate _SB.BL00._HID; evaluate _SB.WF00._HID; evaluate _SB.BT00._HID; evaluate _SB.BT00._CRS' inspect_addon/DSDT_usb0.aml "$w/board.aml" > "$w/acpi.log" 2>&1
for i in 1 2 3 4; do grep -q "YLEN700$i" "$w/acpi.log"; done
if grep -E 'ACPI Error|ACPI Exception|failed with status|AE_ALREADY_EXISTS' "$w/acpi.log"; then exit 1; fi
function compile_efi() {
    clang --target=aarch64-unknown-windows -ffreestanding -fno-stack-protector -fshort-wchar -mno-red-zone -O2 -Wall -Wextra -Werror \
        -I"$mde" -I"$mde/AArch64" -I"$w" -c "$1" -o "$w/Launch.obj"
    lld-link /subsystem:efi_application /entry:EfiMain /nodefaultlib /machine:arm64 /brepro /release /out:"$2" "$w/Launch.obj"
}
compile_efi "$w/Launch.c" "$w/stage/Boot/Y7Battery.efi"
compile_efi battery/tests/reserve.c "$w/ReserveVm.efi"
