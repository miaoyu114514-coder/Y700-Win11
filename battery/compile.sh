#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
w=out/battery-work
if [[ ${1:-} == root ]]; then w=out/battery-root-work; fi
mkdir -p "$w"/stage/{Battery,Boot}
kit="${Y700_WDK:-$(wslpath -u "$(cmd.exe /c echo %USERPROFILE% | tr -d '\r')")/.nuget/y700-wdk-26100/arm/c}"
msvc=${MSVC_INCLUDE:-/mnt/c/Program Files/Microsoft Visual Studio/18/Community/VC/Tools/MSVC/14.52.36418/include}
inc="$kit/Include/10.0.26100.0"
flags=(--target=aarch64-pc-windows-msvc -std=c17 -ffreestanding -fms-extensions -nostdinc -O2 -gcodeview -g -Wall -Wextra -Werror
    -isystem "$(clang -print-resource-dir)/include" -isystem "$inc/shared" -isystem "$msvc" -isystem "$inc/ucrt"
    -D_ARM64_ -DARM64 -D_WIN32_WINNT=0x0a00 -DNTDDI_VERSION=0x0a00000e -DUNICODE -D_UNICODE)
if [[ ${1:-} == root ]]; then
    flags+=(-DY700_ROOT)
    clang "${flags[@]}" -isystem "$inc/um" -fno-stack-protector -c battery/root/device.c -o "$w/device.obj"
    lld-link /nodefaultlib /machine:arm64 /brepro /dynamicbase /nxcompat /opt:ref /opt:icf /subsystem:console /entry:entry \
        /manifest:embed "/manifestuac:level='requireAdministrator' uiAccess='false'" /release /out:"$w/stage/RegisterBattery.exe" \
        /libpath:"$kit/um/arm64" "$w/device.obj" kernel32.lib cfgmgr32.lib setupapi.lib advapi32.lib
fi
for f in driver engine vendor/QcomGlink; do
    clang "${flags[@]}" -DKERNEL -D_KERNEL_MODE -DKMDF_VERSION_MAJOR=1 -DKMDF_VERSION_MINOR=33 -Xclang -cfguard \
        -funwind-tables -fstack-protector-strong -isystem "$inc/km" -isystem "$kit/Include/wdf/kmdf/1.33" \
        -c "battery/$f.c" -o "$w/${f##*/}.obj"
done
clang "${flags[@]}" -isystem "$inc/um" -fno-stack-protector -c battery/check.c -o "$w/check.obj"
lld-link /nodefaultlib /machine:arm64 /brepro /dynamicbase /nxcompat /opt:ref /opt:icf /subsystem:windows /entry:entry \
    /manifest:embed "/manifestuac:level='requireAdministrator' uiAccess='false'" /release /out:"$w/stage/Y700BatteryCheck.exe" \
    /libpath:"$kit/um/arm64" "$w/check.obj" kernel32.lib cfgmgr32.lib user32.lib shell32.lib
