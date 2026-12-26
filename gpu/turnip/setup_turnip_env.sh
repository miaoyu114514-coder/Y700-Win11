#!/usr/bin/env bash
set -euo pipefail

# 1. Fetch llvm-mingw (Linux x86_64 UCRT -> Windows ARM64) if not already extracted
if [ ! -x /tmp/llvm-mingw/bin/aarch64-w64-mingw32-clang ]; then
  echo "=== Querying latest mstorsjo/llvm-mingw release ==="
  URL="$(curl -fsSL https://api.github.com/repos/mstorsjo/llvm-mingw/releases/latest \
    | python3 -c 'import sys,json; r=json.load(sys.stdin); print([a["browser_download_url"] for a in r["assets"] if "ucrt-ubuntu" in a["name"] and "x86_64.tar.xz" in a["name"]][0])')"
  echo "Downloading: $URL"
  curl -fL --retry 3 "$URL" -o /tmp/llvm-mingw.tar.xz
  rm -rf /tmp/llvm-mingw /tmp/llvm-mingw-extract
  mkdir -p /tmp/llvm-mingw-extract
  tar -xf /tmp/llvm-mingw.tar.xz -C /tmp/llvm-mingw-extract
  mv /tmp/llvm-mingw-extract/llvm-mingw-* /tmp/llvm-mingw
  rm -rf /tmp/llvm-mingw-extract /tmp/llvm-mingw.tar.xz
fi
/tmp/llvm-mingw/bin/aarch64-w64-mingw32-clang --version

# 2. Fetch exact Mesa commit 5595ee94083734fd7d065b17fe5495110f9cbfe1 (shallow)
COMMIT="5595ee94083734fd7d065b17fe5495110f9cbfe1"
if [ ! -d /tmp/mesa-y700/.git ]; then
  echo "=== Fetching Mesa commit $COMMIT ==="
  mkdir -p /tmp/mesa-y700
  cd /tmp/mesa-y700
  git init
  git remote add origin https://gitlab.freedesktop.org/mesa/mesa.git
  if ! git fetch --depth 1 origin "$COMMIT"; then
    echo "GitLab fetch failed, trying GitHub mirror..."
    git remote set-url origin https://github.com/mesa3d/mesa.git
    git fetch --depth 1 origin "$COMMIT"
  fi
  git checkout FETCH_HEAD
fi
cd /tmp/mesa-y700
git log -1 --oneline
echo "=== DONE: llvm-mingw + Mesa ready ==="
