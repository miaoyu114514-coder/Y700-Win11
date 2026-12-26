#!/usr/bin/env bash
set -euo pipefail

MESA=/tmp/mesa-y700
MINGW=/tmp/llvm-mingw
BUILD=/tmp/mesa-y700-build

mkdir -p "$MESA/y700_abi"
cp -f /mnt/l/Y700_Win11/out/WOA-Driver-Piano/PianoA830/src/adreno830/NativeAdrenoABI.h "$MESA/y700_abi/NativeAdrenoABI.h"

python3 /mnt/l/Y700_Win11/gpu/turnip/apply_mesa_patch.py

cat > /tmp/arm64-mingw.cross <<EOF
[binaries]
c = '$MINGW/bin/aarch64-w64-mingw32-clang'
cpp = '$MINGW/bin/aarch64-w64-mingw32-clang++'
ar = '$MINGW/bin/aarch64-w64-mingw32-ar'
strip = '$MINGW/bin/aarch64-w64-mingw32-strip'
windres = '$MINGW/bin/aarch64-w64-mingw32-windres'
pkg-config = 'false'

[built-in options]
c_args = ['-Wno-error=incompatible-pointer-types', '-D_WIN32_WINNT=0x0A00']
cpp_args = ['-D_WIN32_WINNT=0x0A00']
c_link_args = ['-static-libgcc', '-Wl,-Bstatic', '-lwinpthread', '-Wl,-Bdynamic']
cpp_link_args = ['-static-libstdc++', '-static-libgcc', '-Wl,-Bstatic', '-lwinpthread', '-Wl,-Bdynamic']

[host_machine]
system = 'windows'
cpu_family = 'aarch64'
cpu = 'aarch64'
endian = 'little'
EOF

rm -rf "$BUILD"
cd "$MESA"
meson setup "$BUILD" \
  --cross-file /tmp/arm64-mingw.cross \
  --buildtype=release \
  -Dplatforms=windows \
  -Dgallium-drivers= \
  -Dvulkan-drivers=freedreno \
  -Dfreedreno-kmds=y700 \
  -Dtu-y700-abi-dir=../../../y700_abi \
  -Dopengl=false \
  -Dgles1=disabled \
  -Dgles2=disabled \
  -Degl=disabled \
  -Dglx=disabled \
  -Dllvm=disabled \
  -Dshared-llvm=disabled \
  -Dxmlconfig=disabled \
  -Dzstd=disabled \
  -Dzlib=enabled \
  -Dvalgrind=disabled \
  -Dlibunwind=disabled \
  -Dlmsensors=disabled \
  -Dperfetto=false \
  -Dbuild-tests=false
