#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
work=out/drivers-work
mkdir -p "$work"
python3 -B drivers/build/firmware.py "$work/firmware.inc"
PYTHONPATH=drivers/build python3 -B - <<'PY'
import firmware
b=firmware.FW.read_bytes()
for i in (0,0x1000,-1,len(b)):
    broken=bytearray(b)
    if i==len(b): broken.pop()
    else: broken[i]^=1
    try: firmware.parse(broken)
    except ValueError: pass
    else: raise AssertionError('corruption accepted')
print('PASS firmware guard: header, payload, trailer, truncation')
PY
gcc -std=c17 -Wall -Wextra -Werror -O1 -fsanitize=address,undefined -fno-sanitize-recover=all -I"$work" drivers/tests/core.c -o "$work/protocol-tests"
"$work/protocol-tests"
