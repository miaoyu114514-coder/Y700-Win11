#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
kit="${Y700_WDK:-$(wslpath -u "$(cmd.exe /c echo %USERPROFILE% | tr -d '\r')")/.nuget/y700-wdk-26100/arm/c}"
msvc=${MSVC_INCLUDE:-/mnt/c/Program Files/Microsoft Visual Studio/18/Community/VC/Tools/MSVC/14.52.36418/include}
inc="$kit/Include/10.0.26100.0"
w=out/wake-work
mkdir -p "$w/stage" "$w/obj"
if [[ "${1:-}" == pon-only || "${1:-}" == shared-only || "${1:-}" == standby-only ]]; then
  python3 -B wake/tests/check_wdf.py
  gcc -std=c17 -Wall -Wextra -Werror -O1 -fsanitize=address,undefined -no-pie wake/tests/pon.c -o "$w/test-pon"
  "$w/test-pon"
else
  if [[ "${1:-}" == compile-only ]]; then
    bash wake/test.sh --host-only | tee "$w/test-host-results.txt"
  else
    bash wake/test.sh | tee "$w/test-results.txt"
  fi
fi
flags=(--target=aarch64-pc-windows-msvc -ffreestanding -fms-extensions -nostdinc -O2 -gcodeview -g
    -Wall -Wextra -Werror -Iwifi/compat -Ibt -Ibt/core -Iwake -I"$w/obj"
    -isystem "$(clang -print-resource-dir)/include" -isystem "$inc/shared" -isystem "$msvc" -isystem "$inc/ucrt"
    -D_ARM64_ -DARM64 -D_WIN32_WINNT=0x0a00 -DNTDDI_VERSION=0x0a00000e -DUNICODE -D_UNICODE
    -Xclang -cfguard -funwind-tables -fstack-protector-strong)
kernel=(-DKERNEL -D_KERNEL_MODE -DKMDF_VERSION_MAJOR=1 -DKMDF_VERSION_MINOR=33
  -isystem "$inc/km" -isystem "$kit/Include/wdf/kmdf/1.33" -isystem "$inc/um")
if [[ "${1:-}" == standby-only ]]; then
  gcc -std=c17 -Wall -Wextra -Werror -O1 -fsanitize=address,undefined -no-pie wake/tests/standby.c -o "$w/test-standby"
  "$w/test-standby"
  clang "${flags[@]}" "${kernel[@]}" -std=c17 -c wake/pon/standby.c -o "$w/obj/standby.obj"
  exit 0
fi
if [[ "${1:-}" == shared-only ]]; then
  gcc -std=c17 -Wall -Wextra -Werror -O1 -fsanitize=address,undefined -no-pie wake/tests/shared.c -o "$w/test-shared"
  "$w/test-shared"
  clang "${flags[@]}" "${kernel[@]}" -std=c17 -c wake/pon/shared.c -o "$w/obj/shared.obj"
  exit 0
fi
clang "${flags[@]}" "${kernel[@]}" -std=c17 -c wake/pon/pon.c -o "$w/obj/pon.obj"

if [[ "${1:-}" == pon-only ]]; then exit 0; fi
python3 -B wake/board/os_port.py
clang "${flags[@]}" "${kernel[@]}" -std=c17 -c wake/bus/bus.c -o "$w/obj/bus.obj"
clang "${flags[@]}" "${kernel[@]}" -std=c17 -Wno-unused-function -c wifi/core/Sm8750Rpmh.c -o "$w/obj/rpmh.obj"
clang++ "${flags[@]}" -std=c++17 -fno-exceptions -fno-rtti -fno-threadsafe-statics -Wno-unused-function -Wno-unused-parameter -Wno-missing-field-initializers -c bt/bt_core.cpp -o "$w/obj/bt_core.obj"
clang++ -DY700_IRQ_TRANSPORT=1 "${flags[@]}" -std=c++17 -fno-exceptions -fno-rtti -fno-threadsafe-statics -Wno-unused-function -Wno-unused-parameter -Wno-missing-field-initializers -c bt/bt_core.cpp -o "$w/obj/irq_core.obj"
clang "${flags[@]}" "${kernel[@]}" -std=c17 -DY700_WAKE_GUARD=1 -c keys/keys.c -o "$w/obj/keys.obj"
clang "${flags[@]}" "${kernel[@]}" -std=c17 -Wno-unused-function -Wno-unused-parameter -c bt/bthx_driver.c -o "$w/obj/root.obj"
