#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
work=out/drivers-work; dest="$work/stage/Boot"; mkdir -p "$dest"
mde=${Y700_MDE:-/root/y700-fw-build/Mu_Basecore/MdePkg/Include}
iasl -we -p "$work/Y700" drivers/uefi/Y700.asl
iasl -d "$work/Y700.aml"
python3 - <<'PY'
from pathlib import Path
import struct
p=Path('out/drivers-work')
a=(p/'Y700.aml').read_bytes()
assert a[:4]==b'SSDT' and struct.unpack_from('<I',a,4)[0]==len(a) and not sum(a)%256
for s in [b'YLEN7001',b'YLEN7002',b'YLEN7003',b'TP00',b'BL00',b'WF00']: assert a.count(s)==1
for n in [8,9,16,18,48,49,50,51,102,103,104,162]: assert a.count(struct.pack('<BHBII',0x86,9,1,0xf100000+4096*n,4096))==1
assert a.count(b'\x86\x09\x00\x01')==22
(p/'ssdt.inc').write_text('static const UINT8 ssdt[]={'+','.join(map(str,a))+'};\n')
PY
acpiexec -b 'evaluate _SB.TP00._HID; evaluate _SB.TP00._CRS; evaluate _SB.BL00._HID; evaluate _SB.BL00._CRS; evaluate _SB.WF00._HID; evaluate _SB.WF00._CRS' inspect_addon/DSDT_usb0.aml "$work/Y700.aml" >"$work/acpi.log" 2>&1
for id in YLEN7001 YLEN7002 YLEN7003; do grep -q "$id" "$work/acpi.log"; done
if grep -E 'ACPI Error|ACPI Exception|failed with status|AE_ALREADY_EXISTS' "$work/acpi.log"; then exit 1; fi
function make_efi() {
    clang --target=aarch64-unknown-windows -ffreestanding -fno-stack-protector -fshort-wchar -mno-red-zone -O2 -Wall -Wextra -Werror \
        -I"$mde" -I"$mde/AArch64" -I"$work" -c "$1" -o "$work/$2.obj"
    lld-link /subsystem:efi_application /entry:EfiMain /nodefaultlib /machine:arm64 /brepro /release /out:"$3" "$work/$2.obj"
}
make_efi drivers/uefi/Launch.c Launch "$dest/Y7Drivers.efi"
make_efi drivers/tests/CheckSsdt.c CheckSsdt "$work/CheckSsdt.efi"
