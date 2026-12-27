#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
w=out/wake-work
mkdir -p "$w"
python3 -B wake/tests/check_wdf.py
host=(-Wall -Wextra -Werror -O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined -no-pie)
for src in wake/tests/pon.c wake/tests/shared.c wake/tests/standby.c wake/tests/keys.c wake/tests/bus.c keys/tests.c keys/bright/test.c; do
    name=$(basename "$src" .c)
    gcc -std=c17 "${host[@]}" "$src" -o "$w/test-$name"
    "$w/test-$name"
done
cxx=(-std=c++17 -Ibt -Ibt/core -ffunction-sections -fdata-sections -Wl,--gc-sections -O1 -fsanitize=address,undefined
    -no-pie -fno-exceptions -fno-rtti wake/tests/transport.cpp)
if [ -f "$w/previous/bt_core.cpp" ] &&
   [ "$(sha256sum "$w/previous/bt_core.cpp" | cut -c1-64)" = 93a7ccb2ca6fe5a5beae69b539eacaee5b4f3da9b271f4ae8b1b673169b8e96f ]; then
    g++ -DBEFORE "${cxx[@]}" -o "$w/test-before"
    "$w/test-before"
fi
g++ "${cxx[@]}" -o "$w/test-transport"
"$w/test-transport"
g++ -DY700_IRQ_TRANSPORT=1 "${cxx[@]}" -o "$w/test-retention"
"$w/test-retention"
for node in bt pon; do iasl -we -p "$w/$node" "wake/board/$node.asl"; done
if [[ "${1:-}" == "--host-only" ]]; then
    echo "Host tests and ASL compilation passed. Board-specific DSDT tests skipped."
    exit 0
fi
python3 -B wake/board/make.py
