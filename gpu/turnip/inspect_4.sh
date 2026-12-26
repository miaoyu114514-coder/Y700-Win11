#!/usr/bin/env bash
set -euo pipefail
cd /tmp/mesa-y700
echo "=== drm.h 40-70 ==="
sed -n '40,70p' include/drm-uapi/drm.h
echo "=== tu_cs_breadcrumbs.cc ==="
cat src/freedreno/vulkan/tu_cs_breadcrumbs.cc
echo "=== tu_knl.cc 1-30 and munmap ==="
sed -n '1,30p' src/freedreno/vulkan/tu_knl.cc
grep -n -C 5 "munmap\|mmap" src/freedreno/vulkan/tu_knl.cc
echo "=== tu_knl.h bo_init & sparse_vma_init ==="
grep -n -C 3 "bo_init)\|sparse_vma_init)" src/freedreno/vulkan/tu_knl.h
