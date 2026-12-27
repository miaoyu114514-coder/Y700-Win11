#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
out=out/dsi-work/r5a/epoch2
src=display_dsi/r5a
mkdir -p "$out"
kit="${Y700_WDK:-$(wslpath -u "$(cmd.exe /c echo %USERPROFILE% | tr -d '\r')")/.nuget/y700-wdk-26100/arm/c}"
inc="$kit/Include/10.0.26100.0"
msvc="/mnt/c/Program Files/Microsoft Visual Studio/18/Community/VC/Tools/MSVC/14.52.36418/include"
common=(--target=aarch64-pc-windows-msvc -std=c17 -ffreestanding -fms-extensions -nostdinc -O2
    -Wall -Wextra -Werror -isystem "$(clang -print-resource-dir)/include"
    -isystem "$inc/shared" -isystem "$msvc" -isystem "$inc/ucrt"
    -D_ARM64_ -DARM64 -D_WIN32_WINNT=0x0a00 -DNTDDI_VERSION=0x0a00000e -DUNICODE -D_UNICODE
    -Xclang -cfguard -funwind-tables -fno-jump-tables -fstack-protector-strong
    -mbranch-protection=pac-ret+b-key -mno-outline-atomics)
clang "${common[@]}" -isystem "$inc/um" -c "$src/Epoch2.c" -o "$out/Epoch.obj"
llvm-nm --undefined-only "$out/Epoch.obj"
