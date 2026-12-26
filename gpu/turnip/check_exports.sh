#!/usr/bin/env bash
set -euo pipefail
grep -n "vk_icd" /tmp/mesa-y700/src/freedreno/vulkan/*.cc /tmp/mesa-y700/src/vulkan/runtime/*.c | head -n 30
