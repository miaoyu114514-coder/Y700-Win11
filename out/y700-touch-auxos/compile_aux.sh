#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
kit="${Y700_WDK:-$(wslpath -u "$(cmd.exe /c echo %USERPROFILE% | tr -d '\r')")/.nuget/y700-wdk-26100/arm/c}"
msvc="/mnt/c/Program Files/Microsoft Visual Studio/18/Community/VC/Tools/MSVC/14.52.36418/include"
inc="$kit/Include/10.0.26100.0"
clang --target=aarch64-pc-windows-msvc -std=c17 -ffreestanding -fms-extensions -nostdinc -O2 -gcodeview -g -Wall -Wextra -Werror \
  -isystem "$(clang -print-resource-dir)/include" -isystem "$inc/shared" -isystem "$msvc" \
  -Iout/drivers-work -Idrivers/common \
  -D_ARM64_ -DARM64 -D_WIN32_WINNT=0x0a00 -DNTDDI_VERSION=0x0a00000e -DUNICODE -D_UNICODE \
  -D_KERNEL_MODE -DKMDF_VERSION_MAJOR=1 -DKMDF_VERSION_MINOR=33 -Xclang -cfguard -funwind-tables -fstack-protector-strong \
  -isystem "$inc/km" -isystem "$kit/Include/wdf/kmdf/1.33" -isystem "$inc/ucrt" \
  -DY_TOUCH_BUILD \
  -c out/y700-touch-auxos/driver_aux.c -o out/y700-touch-auxos/TouchAux.obj
ls -la out/y700-touch-auxos/TouchAux.obj
