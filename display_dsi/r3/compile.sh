#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
w=out/dsi-work/r3
mkdir -p "$w/Bright"
for t in display_dsi/r3/bright/test_power.c keys/bright/test.c; do
    f="$w/$(basename "$t" .c)"
    gcc -std=c17 -Wall -Wextra -Werror -fsanitize=undefined,address -no-pie "$t" -o "$f"
    "$f"
done
kit="${Y700_WDK:-$(wslpath -u "$(cmd.exe /c echo %USERPROFILE% | tr -d '\r')")/.nuget/y700-wdk-26100/arm/c}"
msvc="/mnt/c/Program Files/Microsoft Visual Studio/18/Community/VC/Tools/MSVC/14.52.36418/include"
inc="$kit/Include/10.0.26100.0"
clang --target=aarch64-pc-windows-msvc -std=c17 -ffreestanding -fms-extensions -nostdinc -O2 \
  -gcodeview -g -Wall -Wextra -Werror -Wno-unused-function \
  -isystem "$(clang -print-resource-dir)/include" -isystem "$inc/shared" -isystem "$msvc" -isystem "$inc/ucrt" \
  -D_ARM64_ -DARM64 -D_WIN32_WINNT=0x0a00 -DNTDDI_VERSION=0x0a00000e -DUNICODE -D_UNICODE \
  -DKERNEL -D_KERNEL_MODE -DKMDF_VERSION_MAJOR=1 -DKMDF_VERSION_MINOR=33 -Xclang -cfguard -funwind-tables \
  -fstack-protector-strong -isystem "$inc/km" -isystem "$kit/Include/wdf/kmdf/1.33" -isystem "$inc/um" \
  -c display_dsi/r3/bright/Y700AuxBright.c -o "$w/bright.obj"
