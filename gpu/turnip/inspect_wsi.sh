#!/usr/bin/env bash
set -euo pipefail
cd /tmp/mesa-y700
sed -n '580,760p' src/vulkan/wsi/wsi_common_win32.cpp
