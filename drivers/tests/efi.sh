#!/usr/bin/env bash
# No passthrough. Both the FAT volume and the NVRAM are private disposable files.
set -euo pipefail
cd "$(dirname "$0")/../.."
work=out/drivers-work
q=${Y700_TEST_TOOLS:-/root/.cache/y700-tools/usr}
vm=$(mktemp -d)
trap 'rm -f "$vm/disk.img" "$vm/vars.fd"; rmdir "$vm"' EXIT
truncate -s 64M "$vm/disk.img"
mformat -i "$vm/disk.img" -F ::
mmd -i "$vm/disk.img" ::/EFI ::/EFI/Boot
mcopy -i "$vm/disk.img" "$work/stage/Boot/Y7Drivers.efi" ::/EFI/Boot/bootaa64.efi
mcopy -i "$vm/disk.img" "$work/CheckSsdt.efi" ::/EFI/Boot/UsbHostBoot.efi
cp "$q/share/AAVMF/AAVMF_VARS.fd" "$vm/vars.fd"
timeout 65 "$q/bin/qemu-system-aarch64" -L "$q/share/qemu" -machine virt,acpi=on,gic-version=3 -cpu cortex-a72 -m 768 -smp 2 -accel tcg -nic none -nographic -no-reboot -monitor none \
    -drive "if=pflash,format=raw,unit=0,readonly=on,file=$q/share/AAVMF/AAVMF_CODE.fd" \
    -drive "if=pflash,format=raw,unit=1,file=$vm/vars.fd" -drive "if=virtio,format=raw,file=$vm/disk.img" >"$work/qemu.log" 2>&1
grep -a -F 'Y700-QEMU-XSDT-PASS' "$work/qemu.log"
