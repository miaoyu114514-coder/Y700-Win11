#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
w=out/keys-work
mkdir -p "$w/stage/Keys" "$w/stage/Bright"
gcc -std=c17 -Wall -Wextra -Werror -fsanitize=undefined,address -no-pie keys/tests.c -o "$w/test_keys"
"$w/test_keys"
gcc -std=c17 -Wall -Wextra -Werror -fsanitize=undefined,address -no-pie keys/bright/test.c -o "$w/test_light"
"$w/test_light"
kit="${Y700_WDK:-$(wslpath -u "$(cmd.exe /c echo %USERPROFILE% | tr -d '\r')")/.nuget/y700-wdk-26100/arm/c}"
msvc=${MSVC_INCLUDE:-/mnt/c/Program Files/Microsoft Visual Studio/18/Community/VC/Tools/MSVC/14.52.36418/include}
inc="$kit/Include/10.0.26100.0"
flags=(--target=aarch64-pc-windows-msvc -std=c17 -ffreestanding -fms-extensions -nostdinc -O2 -gcodeview -g -Wall -Wextra -Werror
    -isystem "$(clang -print-resource-dir)/include" -isystem "$inc/shared" -isystem "$msvc" -isystem "$inc/ucrt"
    -D_ARM64_ -DARM64 -D_WIN32_WINNT=0x0a00 -DNTDDI_VERSION=0x0a00000e -DUNICODE -D_UNICODE)
clang "${flags[@]}" -isystem "$inc/um" -fno-stack-protector -c keys/register.c -o "$w/register.obj"
lld-link /nodefaultlib /machine:arm64 /brepro /dynamicbase /nxcompat /opt:ref /opt:icf /subsystem:console /entry:entry \
    /manifest:embed "/manifestuac:level='requireAdministrator' uiAccess='false'" /release /out:"$w/stage/RegisterKeys.exe" \
    /libpath:"$kit/um/arm64" "$w/register.obj" kernel32.lib cfgmgr32.lib setupapi.lib advapi32.lib
kernel=(-DKERNEL -D_KERNEL_MODE -DKMDF_VERSION_MAJOR=1 -DKMDF_VERSION_MINOR=33 -Xclang -cfguard -funwind-tables
  -fstack-protector-strong -isystem "$inc/km" -isystem "$kit/Include/wdf/kmdf/1.33" -DACX_VERSION_MAJOR=1 -DACX_VERSION_MINOR=1
  -isystem "$inc/km/acx/km/1.1" -isystem "$inc/um")
clang "${flags[@]}" "${kernel[@]}" -DY700_WAKE_GUARD=1 -c keys/keys.c -o "$w/keys.obj"
clang "${flags[@]}" "${kernel[@]}" -Wno-unused-function -c keys/bright/Y700AuxBright.c -o "$w/bright.obj"
