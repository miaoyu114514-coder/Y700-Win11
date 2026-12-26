#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"/../..
out=out/adsp-work/TrEE-0008
for v in v7 v8; do
  defs=()
  include="$out"
  if [[ $v == v7 ]]; then defs=(-DREF); include="$out/reference"; fi
  clang -std=c17 -O1 -DDIAG -I"$include" adsp/tree7/compare.c -o "$out/mock-$v"
  "$out/mock-$v" >"$out/results-$v.txt" 2>"$out/trace-$v.txt"
  clang -std=c17 -O1 -I"$out" "${defs[@]}" adsp/tree8/boundary.c -o "$out/boundary-$v"
  "$out/boundary-$v" >"$out/boundary-$v.csv" 2>"$out/boundary-$v.txt"
done
kit="${Y700_WDK:-$(wslpath -u "$(cmd.exe /c echo %USERPROFILE% | tr -d '\r')")/.nuget/y700-wdk-26100/arm/c}"
msvc="/mnt/c/Program Files/Microsoft Visual Studio/18/Community/VC/Tools/MSVC/14.52.36418/include"
inc="$kit/Include/10.0.26100.0"
clang --target=aarch64-pc-windows-msvc -std=c17 -ffreestanding -fms-extensions -nostdinc -O2 -Wall -Wextra -Werror \
  -isystem "$(clang -print-resource-dir)/include" -isystem "$inc/shared" -isystem "$msvc" \
  -D_ARM64_ -DARM64 -D_WIN32_WINNT=0x0a00 -DNTDDI_VERSION=0x0a00000e -DUNICODE -D_UNICODE -D_KERNEL_MODE \
  -Xclang -cfguard -funwind-tables -fstack-protector-strong \
  -isystem "$inc/km" -isystem "$inc/ucrt" \
  -c "$out/Y700TrEE.c" -o "$out/Y700TrEE.obj"
