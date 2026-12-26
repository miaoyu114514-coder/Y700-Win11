#!/usr/bin/env bash
set -euo pipefail
cd /tmp/mesa-y700
grep -n -C 8 "KHR_wayland_surface\|KHR_win32_surface\|KHR_swapchain" src/freedreno/vulkan/tu_device.cc | head -n 50
sed -n '20,45p' src/util/cache_ops_aarch64.c
