#!/usr/bin/env bash
# Optional integration run. Uses a copy of the project's sterile QEMU test disk only.
set -euo pipefail
cd "$(dirname "$0")/../.."
root=$PWD; work=$root/out/drivers-work
src=${Y700_QEMU_PE:?Set Y700_QEMU_PE to the QEMU-only VM source folder (disk.img, original.wim)}
q=${Y700_TEST_TOOLS:-/root/.cache/y700-tools/usr}
kit="${Y700_WDK:-$(wslpath -u "$(cmd.exe /c echo %USERPROFILE% | tr -d '\r')")/.nuget/y700-wdk-26100/arm/c}"
msvc=${MSVC_INCLUDE:-/mnt/c/Program Files/Microsoft Visual Studio/18/Community/VC/Tools/MSVC/14.52.36418/include}
inc="$kit/Include/10.0.26100.0"
vm=$(mktemp -d /tmp/y7-pe.XXXXXXXX)
mode=${Y700_VM_MODE:-ssdt}
case "$mode" in
    ssdt) log=pe ;;
    original) log=pe-original ;;
    inventory) log=pe-inventory ;;
    *) exit 2 ;;
esac
echo "$vm" > "$work/$log-dir.txt"
export PATH="$src/../usr/bin:$PATH" LD_LIBRARY_PATH="$src/../usr/lib/x86_64-linux-gnu:$q/lib/x86_64-linux-gnu" PYTHONPATH="$q/lib/python3/dist-packages"
cd "$vm"
[[ -f "$src/disk.img" && -f "$src/original.wim" ]]
cp "$src/disk.img" disk.img; cp "$src/original.wim" pe.wim
fat=disk.img@@1048576
mdir -i "$fat" ::/ | grep -q 'PE_TEST'
mkdir Y7VM
cp -R "$work/stage/Touch" "$work/stage/Backlight" "$work/stage/Y700Ctl.exe" "$work/stage/Y700-Test.cer" Y7VM/
cp "$work/stage/Y700Check.exe" Y7VM/
sed 's/\r$//;s/$/\r/' "$root/drivers/tools/00-Check.cmd" > Y7VM/00-Check.cmd
if [[ $mode == original ]]; then touch Y7VM/original.flag; fi
clang --target=aarch64-pc-windows-msvc -O2 -ffreestanding -nostdinc -fno-stack-protector -D_ARM64_ -DARM64 -isystem "$(clang -print-resource-dir)/include" -isystem "$inc/shared" -isystem "$inc/um" -isystem "$inc/ucrt" -isystem "$msvc" -c "$root/drivers/tests/pe_cert.c" -o pe.obj
lld-link /machine:arm64 /entry:entry /subsystem:console /nodefaultlib /out:Y7VM/pe_cert.exe /libpath:"$kit/um/arm64" pe.obj advapi32.lib kernel32.lib crypt32.lib
clang --target=aarch64-pc-windows-msvc -O2 -ffreestanding -nostdinc -fno-stack-protector -D_ARM64_ -DARM64 -isystem "$(clang -print-resource-dir)/include" -isystem "$inc/shared" -isystem "$inc/um" -isystem "$inc/ucrt" -isystem "$msvc" -c "$root/drivers/tests/pe_hid.c" -o hid.obj
lld-link /machine:arm64 /entry:entry /subsystem:console /nodefaultlib /out:Y7VM/pe_hid.exe /libpath:"$kit/um/arm64" hid.obj cfgmgr32.lib kernel32.lib hid.lib
sed 's/\r$//;s/$/\r/' "$root/drivers/tests/pe.cmd" > Y7VM/pe.cmd
printf '%s\r\n' '[LaunchApps]' '%SYSTEMROOT%\System32\wpeinit.exe' '%SYSTEMROOT%\System32\cmd.exe, /c X:\Y7VM\pe.cmd' > winpeshl.ini
wimlib-imagex extract pe.wim 1 /Windows/System32/config/SYSTEM --no-acls --dest-dir=. >/dev/null
/usr/bin/python3 "$root/drivers/tests/pe_inbox.py" "$work/full-SYSTEM"
cp "$work/mshidkmdf.inf" mshidkmdf.inf
printf 'add SYSTEM.vm /Windows/System32/config/SYSTEM\nadd mshidkmdf.inf /Windows/INF/mshidkmdf.inf\nadd mshidkmdf.inf /Windows/System32/DriverStore/FileRepository/mshidkmdf.inf_arm64_7c5613d8edf33056/mshidkmdf.inf\nadd Y7VM /Y7VM\nadd winpeshl.ini /Windows/System32/winpeshl.ini\n' | wimlib-imagex update pe.wim 1 --threads=4 >wim.log
mcopy -o -i "$fat" pe.wim ::/sources/boot.wim
mcopy -i "$fat" ::/EFI/Microsoft/Boot/BCD BCD
/usr/bin/python3 - <<'PY'
import hivex
h=hivex.Hivex('BCD',write=True)
n=h.root()
for key in ('Objects','{7619dcc9-fafe-11d9-b411-000476eba25f}','Elements'):
    n=h.node_get_child(n,key)
    assert n
k=h.node_get_child(n,'16000049') or h.node_add_child(n,'16000049')
h.node_set_value(k,{'key':'Element','t':3,'value':b'\x01'}) # Windows TESTSIGNING, disposable VM only
h.commit('BCD.test')
PY
mcopy -o -i "$fat" BCD.test ::/EFI/Microsoft/Boot/BCD
if [[ $mode != original ]]; then
    mren -i "$fat" ::/EFI/Boot/bootaa64.efi ::/EFI/Boot/UsbHostBoot.efi
    mcopy -i "$fat" "$work/stage/Boot/Y7Drivers.efi" ::/EFI/Boot/bootaa64.efi
fi
truncate -s 64M output.img
mformat -i output.img -F ::
touch VMTEST.Y7; mcopy -i output.img VMTEST.Y7 ::/
export QEMU_MODULE_DIR="$q/lib/x86_64-linux-gnu/qemu"
cp "$q/share/AAVMF/AAVMF_VARS.fd" vars.fd
timeout 320 "$q/bin/qemu-system-aarch64" -L "$q/share/qemu" -M virt,gic-version=3,virtualization=on -cpu max,sve=off,pauth-impdef=on -accel tcg,thread=multi -smp 4 -m 4096 -nodefaults -display none -nic none -no-reboot -monitor unix:mon.sock,server=on,wait=off -serial file:serial.log -drive if=pflash,format=raw,readonly=on,file="$q/share/AAVMF/AAVMF_CODE.fd" -drive if=pflash,format=raw,file=vars.fd -device ramfb -device qemu-xhci -device usb-kbd -device usb-tablet -drive if=none,id=pe,format=raw,file=disk.img -device usb-storage,drive=pe,bootindex=1 -drive if=none,id=results,format=raw,file=output.img -device usb-storage,drive=results
mtype -i output.img ::/vm.log > "$work/$log.log"
mtype -i output.img ::/setup.log > "$work/$log-setup.log" || true
grep -aE 'testsigning|cert=|light=|touch=|bounds=|hid=|result=|Y700-VM-END|check=|store=|present=|NO_ACPI|INTERFACES_OK' "$work/$log.log"
checks=('cert=0' 'check=0' 'Y700Touch store=yes' 'Y700Backlight store=yes' Y700-VM-END)
if [[ $mode != original ]]; then
    checks+=('light=0' 'touch=0' 'bounds=2' 'hid=0' 'HID-compliant touch screen' 'INTERFACES_OK' 'CHECK_DRIVER')
    if [[ $mode == inventory ]]; then checks+=('match=Y7Drivers'); fi
else
    checks+=('ACPI\YLEN7001 present=no' 'ACPI\YLEN7002 present=no' 'NO_ACPI')
fi
for check in "${checks[@]}"; do grep -aFq "$check" "$work/$log.log" || { echo "Missing: $check"; exit 1; }; done
