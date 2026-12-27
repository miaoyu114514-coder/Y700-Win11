#!/usr/bin/env bash
set -euo pipefail
ulimit -c 0
cd "$(dirname "$0")/../../.."
out=out/dsi-work/pulse-12946/build
src=display_dsi/diag/pulse
mkdir -p "$out"
kit="${Y700_WDK:-$(wslpath -u "$(cmd.exe /c echo %USERPROFILE% | tr -d '\r')")/.nuget/y700-wdk-26100/arm/c}"
msvc="/mnt/c/Program Files/Microsoft Visual Studio/18/Community/VC/Tools/MSVC/14.52.36418/include"
inc="$kit/Include/10.0.26100.0"
clang --target=aarch64-pc-windows-msvc -std=c17 -ffreestanding -fms-extensions -nostdinc -O2 \
    -Wall -Wextra -Werror -isystem "$(clang -print-resource-dir)/include" \
    -isystem "$inc/shared" -isystem "$msvc" -isystem "$inc/ucrt" -isystem "$inc/km" \
    -D_ARM64_ -DARM64 -D_WIN32_WINNT=0x0a00 -DNTDDI_VERSION=0x0a00000e -DUNICODE -D_UNICODE \
    -DKERNEL -D_KERNEL_MODE -Xclang -cfguard -funwind-tables -fstack-protector-strong \
    -c "$src/Y700PanelPulse.c" -o "$out/PanelPulse.obj"
gcc -std=c17 -Wno-multichar -O1 -Wall -Wextra -Werror -D_GNU_SOURCE -fshort-wchar -no-pie \
    -fsanitize=address,undefined -fno-sanitize-recover=all -I"$src/mock" "$src/test.c" -o "$out/pulse-test"
"$out/pulse-test" "$out/sim-pulse.bin" "$out/sim-gap.bin"
