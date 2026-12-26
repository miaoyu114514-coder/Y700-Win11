#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
kit="${Y700_WDK:-$(wslpath -u "$(cmd.exe /c echo %USERPROFILE% | tr -d '\r')")/.nuget/y700-wdk-26100/arm/c}"
msvc=${MSVC_INCLUDE:-/mnt/c/Program Files/Microsoft Visual Studio/18/Community/VC/Tools/MSVC/14.52.36418/include}
inc="$kit/Include/10.0.26100.0"
work=out/wifi-work
dest="$work/stage"
mkdir -p "$dest/Wifi" "$work/symbols"

common_flags=(
    --target=aarch64-pc-windows-msvc -ffreestanding -fms-extensions -nostdinc -O2 -gcodeview -g
    -Wall -Wextra
    -Iwifi/compat -Iwifi -Iwifi/core
    -isystem "$(clang -print-resource-dir)/include"
    -isystem "$inc/shared"
    -isystem "$msvc"
    -D_ARM64_ -DARM64 -D_WIN32_WINNT=0x0a00 -DNTDDI_VERSION=0x0a00000e -DUNICODE -D_UNICODE
)
km_flags=(
    -D_KERNEL_MODE -DNDIS_MINIPORT_DRIVER=1 -DNDIS630_MINIPORT=1 -DNDIS_SUPPORT_NDIS630=1
    -Xclang -cfguard -funwind-tables -fstack-protector-strong
    -isystem "$inc/km" -isystem "$inc/ucrt"
)

# 1. Pure C17 NDIS 6.30 Ethernet Miniport + Control Device
clang "${common_flags[@]}" -std=c17 "${km_flags[@]}" -Wno-unused-parameter -Werror \
    -c wifi/ndis_driver.c -o "$work/ndis_driver.obj"

# 2. Pure C17 SM8750 RPMh DRV-2 active TCS driver + QRTR router
clang "${common_flags[@]}" -std=c17 "${km_flags[@]}" \
    -Wno-unused-function -c wifi/core/Sm8750Rpmh.c -o "$work/Sm8750Rpmh.obj"
clang "${common_flags[@]}" -std=c17 "${km_flags[@]}" \
    -Wno-unused-function -c wifi/core/WifiQrtr.c -o "$work/WifiQrtr.obj"

# 3. Pure C++17 WCN7860 hardware + STA + WPA2 + DP core (zero WDK headers!)
clang++ "${common_flags[@]}" -std=c++17 -fno-exceptions -fno-rtti -fno-threadsafe-statics \
    -Xclang -cfguard -funwind-tables -fstack-protector-strong -isystem "$inc/ucrt" \
    -Wno-unused-function -Wno-missing-field-initializers -c wifi/wifi_core.cpp -o "$work/wifi_core.obj"

# 4. User-mode ARM64 CLI tool
clang "${common_flags[@]}" -std=c17 -isystem "$inc/um" -isystem "$inc/ucrt" -fno-stack-protector -Werror \
    -c wifi/Y700WifiCtl.c -o "$work/Y700WifiCtl.obj"

lld-link /nodefaultlib /machine:arm64 /brepro /dynamicbase /nxcompat /opt:ref /opt:icf \
    /subsystem:console /entry:entry /release \
    /out:"$dest/Y700WifiCtl.exe" \
    /libpath:"$kit/um/arm64" \
    "$work/Y700WifiCtl.obj" shell32.lib kernel32.lib user32.lib

echo "Compiled Y700Wifi NDIS 6.30 objects and Y700WifiCtl.exe successfully."
