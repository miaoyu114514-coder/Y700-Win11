#!/usr/bin/env bash
set -euo pipefail

MESA=/tmp/mesa-y700
MINGW=/tmp/llvm-mingw
STAGE=/mnt/l/Y700_Win11/out/gpu-work/stage
WORK=/tmp/vktest-build
mkdir -p "$WORK"

# 1. Compile GLSL -> SPIR-V C headers via glslangValidator
glslangValidator -V --vn tri_vert_spv /mnt/l/Y700_Win11/gpu/turnip/tri.vert -o "$WORK/tri_vert_spv.h"
glslangValidator -V --vn tri_frag_spv /mnt/l/Y700_Win11/gpu/turnip/tri.frag -o "$WORK/tri_frag_spv.h"

# 2. Cross-compile Y700VkTest.exe for Windows ARM64
"$MINGW/bin/aarch64-w64-mingw32-clang" -O2 \
  -I"$MESA/include" -I"$WORK" \
  /mnt/l/Y700_Win11/gpu/turnip/Y700VkTest.c \
  -static-libgcc -o "$STAGE/Y700VkTest.exe"

# 3. Copy libz-1.dll alongside vulkan_freedreno.dll
cp -f /tmp/mesa-y700-build/subprojects/zlib-1.3.1/libz-1.dll "$STAGE/libz-1.dll"

ls -lh "$STAGE/vulkan_freedreno.dll" "$STAGE/libz-1.dll" "$STAGE/freedreno_icd.aarch64.json" "$STAGE/Y700VkTest.exe"
