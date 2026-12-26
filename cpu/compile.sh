#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
kit="${Y700_WDK:-$(wslpath -u "$(cmd.exe /c echo %USERPROFILE% | tr -d '\r')")/.nuget/y700-wdk-26100/arm/c}"
msvc=${MSVC_INCLUDE:-/mnt/c/Program Files/Microsoft Visual Studio/18/Community/VC/Tools/MSVC/14.52.36418/include}
inc="$kit/Include/10.0.26100.0"
work=out/cpu-work
dest="$work/stage"
mkdir -p "$dest"

common_flags=(
    --target=aarch64-pc-windows-msvc -ffreestanding -fms-extensions -nostdinc -O2
    -Wall -Wextra
    -Icpu -Iout/WOA-Driver-Piano/PianoWcn7860
    -isystem "$(clang -print-resource-dir)/include"
    -isystem "$inc/shared"
    -isystem "$msvc"
    -D_ARM64_ -DARM64 -D_WIN32_WINNT=0x0a00 -DNTDDI_VERSION=0x0a00000e -DUNICODE -D_UNICODE
)

# 1. Pure C++17 WDM kernel driver Y700ScmiPerf.sys
clang++ "${common_flags[@]}" -std=c++17 -D_KERNEL_MODE -fno-exceptions -fno-rtti -fno-threadsafe-statics \
    -Xclang -cfguard -funwind-tables -fstack-protector-strong \
    -isystem "$inc/km" -isystem "$inc/ucrt" \
    -Wno-unused-parameter -Wno-unused-function -Wno-missing-field-initializers \
    -c cpu/Y700ScmiPerf.cpp -o "$work/Y700ScmiPerf.obj"

# 2. User-mode ARM64 CLI tool Y700CpuCtl.exe
clang "${common_flags[@]}" -std=c17 -isystem "$inc/um" -isystem "$inc/ucrt" -fno-stack-protector \
    -Wno-unused-parameter \
    -c cpu/Y700CpuCtl.c -o "$work/Y700CpuCtl.obj"

lld-link /nodefaultlib /machine:arm64 /brepro /dynamicbase /nxcompat /opt:ref /opt:icf \
    /subsystem:console /entry:mainCRTStartup /release \
    /out:"$dest/Y700CpuCtl.exe" \
    /libpath:"$kit/um/arm64" \
    "$work/Y700CpuCtl.obj" shell32.lib kernel32.lib user32.lib

echo "Compiled Y700ScmiPerf.obj and Y700CpuCtl.exe successfully."
