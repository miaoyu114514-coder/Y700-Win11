#!/usr/bin/env bash
set -euo pipefail
cd /tmp/mesa-y700
echo "=== tu_wsi.cc ==="
cat src/freedreno/vulkan/tu_wsi.cc
echo "=== src/freedreno/vulkan/meson.build (lines 95-260) ==="
sed -n '95,260p' src/freedreno/vulkan/meson.build
