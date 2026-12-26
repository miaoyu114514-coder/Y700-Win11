#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
kit="${Y700_WDK:-$(wslpath -u "$(cmd.exe /c echo %USERPROFILE% | tr -d '\r')")/.nuget/y700-wdk-26100/arm/c}"
msvc=${MSVC_INCLUDE:-/mnt/c/Program Files/Microsoft Visual Studio/18/Community/VC/Tools/MSVC/14.52.36418/include}
inc="$kit/Include/10.0.26100.0"
work=out/bt-work
dest="$work/stage"
mkdir -p "$dest/Bt" "$work/symbols"

common_flags=(
    --target=aarch64-pc-windows-msvc -ffreestanding -fms-extensions -nostdinc -O2 -gcodeview -g
    -Wall -Wextra
    -Iwifi/compat -Ibt -Ibt/core
    -isystem "$(clang -print-resource-dir)/include"
    -isystem "$inc/shared"
    -isystem "$msvc"
    -D_ARM64_ -DARM64 -D_WIN32_WINNT=0x0a00 -DNTDDI_VERSION=0x0a00000e -DUNICODE -D_UNICODE
)
km_flags=(
    -D_KERNEL_MODE
    -Xclang -cfguard -funwind-tables -fstack-protector-strong
    -isystem "$inc/km" -isystem "$inc/ucrt"
)

# 1. Pure C17 WDM Lower Filter Driver (BthX <-> BthMini.sys)
clang "${common_flags[@]}" -std=c17 "${km_flags[@]}" -Wno-unused-parameter -Wno-unused-function \
    -c bt/bthx_driver.c -o "$work/bthx_driver.obj"

# 2. Pure C17 SM8750 RPMh DRV-2 active TCS driver
clang "${common_flags[@]}" -std=c17 "${km_flags[@]}" -Wno-unused-function \
    -c wifi/core/Sm8750Rpmh.c -o "$work/Sm8750Rpmh.obj"

# 3. Pure C++17 WCN7860 Bluetooth Core (zero WDK headers!)
clang++ "${common_flags[@]}" -std=c++17 -fno-exceptions -fno-rtti -fno-threadsafe-statics \
    -Xclang -cfguard -funwind-tables -fstack-protector-strong -isystem "$inc/ucrt" \
    -Wno-unused-function -Wno-unused-parameter -Wno-missing-field-initializers \
    -c bt/bt_core.cpp -o "$work/bt_core.obj"

# 4. User-mode ARM64 CLI + Zero-Reboot ROOT\Y700BT Installer
clang "${common_flags[@]}" -std=c17 -isystem "$inc/um" -isystem "$inc/ucrt" -fno-stack-protector \
    -Wno-unused-parameter \
    -c bt/Y700BtCtl.c -o "$work/Y700BtCtl.obj"

lld-link /nodefaultlib /machine:arm64 /brepro /dynamicbase /nxcompat /opt:ref /opt:icf \
    /subsystem:console /entry:mainCRTStartup /release \
    /out:"$dest/Y700BtCtl.exe" \
    /libpath:"$kit/um/arm64" \
    "$work/Y700BtCtl.obj" shell32.lib kernel32.lib user32.lib setupapi.lib newdev.lib

echo "Compiled Y700Bt BthX objects and Y700BtCtl.exe successfully."
