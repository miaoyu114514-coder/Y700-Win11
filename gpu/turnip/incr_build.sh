#!/usr/bin/env bash
set -euo pipefail
python3 /mnt/l/Y700_Win11/gpu/turnip/apply_mesa_patch.py
ninja -C /tmp/mesa-y700-build -j"$(nproc)" -k 0
ls -lh /tmp/mesa-y700-build/src/freedreno/vulkan/*vulkan_freedreno* /tmp/mesa-y700-build/src/freedreno/vulkan/*freedreno_icd*
