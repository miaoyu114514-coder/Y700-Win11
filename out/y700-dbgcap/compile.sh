#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
kit="${Y700_WDK:-$(wslpath -u "$(cmd.exe /c echo %USERPROFILE% | tr -d '\r')")/.nuget/y700-wdk-26100/arm/c}"
msvc="/mnt/c/Program Files/Microsoft Visual Studio/18/Community/VC/Tools/MSVC/14.52.36418/include"
inc="$kit/Include/10.0.26100.0"
clang --target=aarch64-pc-windows-msvc -std=c17 -ffreestanding -fms-extensions -nostdinc -O2 -Wall -Wextra -Werror \
  -isystem "$(clang -print-resource-dir)/include" -isystem "$inc/shared" -isystem "$msvc" \
  -D_ARM64_ -DARM64 -D_WIN32_WINNT=0x0a00 -DNTDDI_VERSION=0x0a00000e -DUNICODE -D_UNICODE -D_KERNEL_MODE \
  -Xclang -cfguard -funwind-tables -fstack-protector-strong \
  -isystem "$inc/km" -isystem "$inc/ucrt" \
  -c out/y700-dbgcap/Y700DbgCap.c -o out/y700-dbgcap/Y700DbgCap.obj
ls -la out/y700-dbgcap/Y700DbgCap.obj
