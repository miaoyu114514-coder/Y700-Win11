#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
kit="${Y700_WDK:-$(wslpath -u "$(cmd.exe /c echo %USERPROFILE% | tr -d '\r')")/.nuget/y700-wdk-26100/arm/c}"
msvc=${MSVC_INCLUDE:-/mnt/c/Program Files/Microsoft Visual Studio/18/Community/VC/Tools/MSVC/14.52.36418/include}
inc="$kit/Include/10.0.26100.0"; lib="$kit/Lib/10.0.26100.0/km/arm64"
work=out/drivers-work; dest="$work/stage"
mkdir -p "$dest"/{Touch,Backlight,Boot} "$work/symbols"
flags=(--target=aarch64-pc-windows-msvc -std=c17 -ffreestanding -fms-extensions -nostdinc -O2 -gcodeview -g -Wall -Wextra -Werror
    -isystem "$(clang -print-resource-dir)/include" -isystem "$inc/shared" -isystem "$msvc" -I"$work"
    -D_ARM64_ -DARM64 -D_WIN32_WINNT=0x0a00 -DNTDDI_VERSION=0x0a00000e -DUNICODE -D_UNICODE)
kmdf=( -D_KERNEL_MODE -DKMDF_VERSION_MAJOR=1 -DKMDF_VERSION_MINOR=33 -Xclang -cfguard -funwind-tables -fstack-protector-strong -isystem "$inc/km" -isystem "$kit/Include/wdf/kmdf/1.33" -isystem "$inc/ucrt" )
link=(/nodefaultlib /machine:arm64 /brepro /dynamicbase /nxcompat /opt:ref /opt:icf)
function make_driver() {
    local name=$1; shift
    clang "${flags[@]}" "${kmdf[@]}" "$@" -c drivers/common/driver.c -o "$work/$name.obj"
}
make_driver Backlight
python3 drivers/build/firmware.py "$work/firmware.inc"
make_driver Touch -DY_TOUCH_BUILD
catopts=( -isystem "$inc/um" -isystem "$inc/ucrt" -fno-stack-protector )
clang "${flags[@]}" "${catopts[@]}" -c drivers/tools/Y700Ctl.c -o "$work/ctl.obj"
lld-link "${link[@]}" /subsystem:console /entry:entry /release /out:"$dest/Y700Ctl.exe" /libpath:"$kit/um/arm64" "$work/ctl.obj" cfgmgr32.lib shell32.lib kernel32.lib user32.lib
