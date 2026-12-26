#!/usr/bin/env bash
set -euo pipefail
DLL=/tmp/mesa-y700-build/src/freedreno/vulkan/libvulkan_freedreno.dll
echo "=== DLL Imported Libraries ==="
/tmp/llvm-mingw/bin/llvm-readobj --coff-imports "$DLL" | grep -E "^\s*Name:" | sort -u
echo "=== DLL Exports ==="
/tmp/llvm-mingw/bin/llvm-readobj --coff-exports "$DLL" | grep -E "^\s*Name:"
echo "=== Copy vulkan_freedreno.dll + freedreno_icd.aarch64.json to stage ==="
STAGE=/mnt/l/Y700_Win11/out/gpu-work/stage
cp -f "$DLL" "$STAGE/vulkan_freedreno.dll"
cat > "$STAGE/freedreno_icd.aarch64.json" <<'JSON'
{
    "ICD": {
        "api_version": "1.4.354",
        "library_arch": "64",
        "library_path": "C:\\Y700Gpu\\vulkan_freedreno.dll"
    },
    "file_format_version": "1.0.1"
}
JSON
ls -lh "$STAGE/vulkan_freedreno.dll" "$STAGE/freedreno_icd.aarch64.json"
