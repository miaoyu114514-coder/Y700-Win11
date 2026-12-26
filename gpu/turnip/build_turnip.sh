#!/usr/bin/env bash
set -euo pipefail

if ! command -v glslangValidator >/dev/null 2>&1; then
  apt-get update -qq && apt-get install -y -qq glslang-tools
fi

bash /mnt/l/Y700_Win11/gpu/turnip/configure_mesa.sh

echo "=== Building Windows ARM64 vulkan_freedreno.dll (Mesa Turnip) ==="
ninja -C /tmp/mesa-y700-build -j"$(nproc)"
ls -lh /tmp/mesa-y700-build/src/freedreno/vulkan/*vulkan_freedreno* /tmp/mesa-y700-build/src/freedreno/vulkan/*freedreno_icd*
