#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
kit="${Y700_WDK:-$(wslpath -u "$(cmd.exe /c echo %USERPROFILE% | tr -d '\r')")/.nuget/y700-wdk-26100/arm/c}"
msvc=${MSVC_INCLUDE:-/mnt/c/Program Files/Microsoft Visual Studio/18/Community/VC/Tools/MSVC/14.52.36418/include}
inc="$kit/Include/10.0.26100.0"
work=out/display-work
mkdir -p "$work/obj" "$work/stage" "$work/symbols"

flags=(
  --target=aarch64-pc-windows-msvc
  -std=c++17
  -ffreestanding -fms-extensions -fms-compatibility -nostdinc
  -fno-exceptions -fno-rtti -fno-threadsafe-statics
  -O2 -gcodeview -g
  -Wno-unknown-pragmas -Wno-microsoft-enum-value -Wno-unused-parameter
  -Wno-missing-field-initializers -Wno-ignored-attributes -Wno-switch
  -Wno-deprecated-declarations -Wno-unused-function -Wno-reorder-ctor
  -Wno-writable-strings -Wno-sign-compare -Wno-nonportable-include-path
  -isystem "$(clang++ -print-resource-dir)/include"
  -isystem "$inc/shared"
  -isystem "$msvc"
  -isystem "$inc/km"
  -isystem "$inc/ucrt"
  -isystem "$inc/um"
  -Idisplay_kmdod
  -D_ARM64_ -DARM64 -D_WIN32_WINNT=0x0a00 -DNTDDI_VERSION=0x0a00000e
  -DUNICODE -D_UNICODE -D_KERNEL_MODE
  -Xclang -cfguard -funwind-tables -fstack-protector-strong
)

for src in bdd bdd_ddi bdd_dmm bdd_util bltfuncs blthw memory y700_bright; do
  echo "  CC display_kmdod/${src}.cxx"
  clang++ "${flags[@]}" -c "display_kmdod/${src}.cxx" -o "$work/obj/${src}.obj"
done

echo "All KMDOD objects compiled OK."
