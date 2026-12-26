#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"/..
out=out/adsp-work
mkdir -p "$out"
clang --target=aarch64-linux-gnu -c adsp/cleanup.S -o "$out/cleanup.o"
llvm-objcopy -O binary -j .text "$out/cleanup.o" "$out/cleanup.bin"
for v in old new; do
    opts=()
    if [[ $v == new ]]; then opts=(-DDIAG); fi
    clang -std=c17 -O1 -I"$out" "${opts[@]}" adsp/trace_test.c -o "$out/mock-$v"
    "$out/mock-$v" >"$out/results-$v.txt" 2>"$out/trace-$v.txt"
done
cmp "$out/results-old.txt" "$out/results-new.txt"
echo 'PASS: mocked SMC outcomes, values and call counts agree'
kit="${Y700_WDK:-$(wslpath -u "$(cmd.exe /c echo %USERPROFILE% | tr -d '\r')")/.nuget/y700-wdk-26100/arm/c}"
msvc="/mnt/c/Program Files/Microsoft Visual Studio/18/Community/VC/Tools/MSVC/14.52.36418/include"
inc="$kit/Include/10.0.26100.0"
clang --target=aarch64-pc-windows-msvc -std=c17 -ffreestanding -fms-extensions -nostdinc -O2 -Wall -Wextra -Werror \
  -isystem "$(clang -print-resource-dir)/include" -isystem "$inc/shared" -isystem "$msvc" \
  -D_ARM64_ -DARM64 -D_WIN32_WINNT=0x0a00 -DNTDDI_VERSION=0x0a00000e -DUNICODE -D_UNICODE -D_KERNEL_MODE \
  -Xclang -cfguard -funwind-tables -fstack-protector-strong \
  -isystem "$inc/km" -isystem "$inc/ucrt" \
  -c "$out/Y700TrEE.c" -o "$out/Y700TrEE.obj"
