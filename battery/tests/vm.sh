#!/usr/bin/env bash
# Optional integration run. Uses a copy of the project's sterile QEMU test disk only.
set -euo pipefail
cd "$(dirname "$0")/../.."
root=$PWD; work=$root/out/battery-work
src=${Y700_QEMU_PE:?Set Y700_QEMU_PE to the QEMU-only VM source folder (disk.img, original.wim)}
q=${Y700_TEST_TOOLS:-/root/.cache/y700-tools/usr}
kit="${Y700_WDK:-$(wslpath -u "$(cmd.exe /c echo %USERPROFILE% | tr -d '\r')")/.nuget/y700-wdk-26100/arm/c}"
msvc=${MSVC_INCLUDE:-/mnt/c/Program Files/Microsoft Visual Studio/18/Community/VC/Tools/MSVC/14.52.36418/include}
inc="$kit/Include/10.0.26100.0"
vm=$(mktemp -d /tmp/y7-battery.XXXXXXXX)
echo "$vm" > "$work/vm-dir.txt"
export PATH="$src/../usr/bin:$PATH" LD_LIBRARY_PATH="$src/../usr/lib/x86_64-linux-gnu:$q/lib/x86_64-linux-gnu" PYTHONPATH="$q/lib/python3/dist-packages"
cd "$vm"
[[ -f "$src/disk.img" && -f "$src/original.wim" ]]
cp "$src/disk.img" disk.img; cp "$src/original.wim" pe.wim
fat=disk.img@@1048576
mdir -i "$fat" ::/ | grep -q 'PE_TEST'
mkdir Y7VM
cp -R "$work/stage/Battery" "$work/stage/Y700BatteryCheck.exe" "$work/stage/Y700-Test.cer" Y7VM/
clang --target=aarch64-pc-windows-msvc -O2 -ffreestanding -nostdinc -fno-stack-protector -D_ARM64_ -DARM64 -isystem "$(clang -print-resource-dir)/include" -isystem "$inc/shared" -isystem "$inc/um" -isystem "$inc/ucrt" -isystem "$msvc" -c "$root/drivers/tests/pe_cert.c" -o pe.obj
lld-link /machine:arm64 /entry:entry /subsystem:console /nodefaultlib /out:Y7VM/pe_cert.exe /libpath:"$kit/um/arm64" pe.obj advapi32.lib kernel32.lib crypt32.lib
echo '#include <windows.h>' > delay.c
echo 'void entry(void) {Sleep(6500);ExitProcess(0);}' >>delay.c
clang --target=aarch64-pc-windows-msvc -O2 -ffreestanding -nostdinc -fno-stack-protector -D_ARM64_ -DARM64 -isystem "$(clang -print-resource-dir)/include" -isystem "$inc/shared" -isystem "$inc/um" -isystem "$inc/ucrt" -isystem "$msvc" -c delay.c -o delay.obj
lld-link /machine:arm64 /entry:entry /subsystem:console /nodefaultlib /out:Y7VM/delay.exe /libpath:"$kit/um/arm64" delay.obj kernel32.lib
clang --target=aarch64-pc-windows-msvc -O2 -ffreestanding -nostdinc -fno-stack-protector -D_ARM64_ -DARM64 -isystem "$(clang -print-resource-dir)/include" -isystem "$inc/shared" -isystem "$inc/um" -isystem "$inc/ucrt" -isystem "$msvc" -c "$root/battery/tests/verify.c" -o verify.obj
lld-link /machine:arm64 /entry:entry /subsystem:console /nodefaultlib /out:Y7VM/verify.exe /libpath:"$kit/um/arm64" verify.obj kernel32.lib
sed 's/\r$//;s/$/\r/' "$root/battery/tests/vm.cmd" > Y7VM/pe.cmd
printf '%s\r\n' '[LaunchApps]' '%SYSTEMROOT%\System32\wpeinit.exe' '%SYSTEMROOT%\System32\cmd.exe, /c X:\Y7VM\pe.cmd' > winpeshl.ini
printf 'add Y7VM /Y7VM\nadd winpeshl.ini /Windows/System32/winpeshl.ini\n' | wimlib-imagex update pe.wim 1 --threads=4 >wim.log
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
mren -i "$fat" ::/EFI/Boot/bootaa64.efi ::/EFI/Boot/WinVm.efi
mcopy -i "$fat" "$work/ReserveVm.efi" ::/EFI/Boot/UsbHostBoot.efi
mcopy -i "$fat" "$work/stage/Boot/Y7Battery.efi" ::/EFI/Boot/bootaa64.efi
python3 -u "$root/battery/tests/peer.py" > peer.log 2>&1 &
peer=$!
python3 "$root/battery/tests/screen.py" > screen.log 2>&1 &
screen=$!
trap 'kill "$peer" "$screen" 2>/dev/null || true' EXIT
truncate -s 64M output.img
mformat -i output.img -F ::
touch VMTEST.Y7; mcopy -i output.img VMTEST.Y7 ::/
export QEMU_MODULE_DIR="$q/lib/x86_64-linux-gnu/qemu"
cp "$q/share/AAVMF/AAVMF_VARS.fd" vars.fd
timeout 320 "$q/bin/qemu-system-aarch64" -L "$q/share/qemu" -object memory-backend-file,id=vmram,size=4G,mem-path=ram.bin,share=on -M virt,memory-backend=vmram,gic-version=3,virtualization=on -cpu max,sve=off,pauth-impdef=on -accel tcg,thread=multi -smp 4 -m 4096 -nodefaults -display none -nic none -no-reboot -monitor unix:mon.sock,server=on,wait=off -serial file:serial.log -drive if=pflash,format=raw,readonly=on,file="$q/share/AAVMF/AAVMF_CODE.fd" -drive if=pflash,format=raw,file=vars.fd -device ramfb -device qemu-xhci -device usb-kbd -device usb-tablet -drive if=none,id=pe,format=raw,file=disk.img -device usb-storage,drive=pe,bootindex=1 -drive if=none,id=results,format=raw,file=output.img -device usb-storage,drive=results
bash "$root/battery/tests/results.sh" "$work"
