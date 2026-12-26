#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
set -euo pipefail
cd "$(dirname "$0")"
: "${MDE_INCLUDE:?Set MDE_INCLUDE to Mu_Basecore/MdePkg/Include}"
test -f "$MDE_INCLUDE/Uefi.h"
out=build/EFI/AuxOS
mkdir -p "$out"
for app in AuxLaunch AuxWin11; do
    clang --target=aarch64-unknown-windows -ffreestanding -fno-stack-protector \
        -fshort-wchar -mno-red-zone -O2 -Wall -Wextra -Werror \
        -I"$MDE_INCLUDE" -I"$MDE_INCLUDE/AArch64" \
        -c "$app.c" -o "build/$app.obj"
    # Link timestamps from the two ESP executables in the DP snapshot.
    stamp=1798115172
    if [[ "$app" == AuxWin11 ]]; then stamp=1798209561; fi
    lld-link /timestamp:"$stamp" /subsystem:efi_application /entry:EfiMain /nodefaultlib /machine:arm64 \
        /out:"$out/$app.efi" "build/$app.obj"
done
dtc -q -I dts -O dtb -o "$out/y700_auxos.dtb" y700_auxos_dp.dts
sha256sum "$out"/AuxLaunch.efi "$out"/AuxWin11.efi "$out"/y700_auxos.dtb
