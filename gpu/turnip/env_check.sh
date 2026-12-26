#!/usr/bin/env bash
for t in meson ninja clang clang++ lld-link flex bison pkg-config curl tar xz git python3; do
  printf "%-18s: %s\n" "$t" "$(command -v "$t" || echo MISSING)"
done
ls -la ~ /tmp | head -n 40
df -h /tmp /mnt/l
