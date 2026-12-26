#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
w=out/audio-work/tests
mkdir -p "$w"
flags=(-O1 -g -no-pie -fno-omit-frame-pointer -fsanitize=address,undefined -Wall -Wextra -Werror -Iaudio/vendor -Iaudio)
export UBSAN_OPTIONS=halt_on_error=1
if [[ -n "${Y700_ACF:-}" || -n "${Y700_ACDB:-}" ]]; then
    python3 -B audio/profiles.py
else
    mkdir -p out/audio-work
    cp audio/auxos/profile.inc out/audio-work/profile.inc
fi
gcc -std=c17 "${flags[@]}" audio/verify_mi2s.c audio/vendor/*.c -o "$w/mix"
"$w/mix"
gcc -std=c17 "${flags[@]}" audio/tests/host.c audio/vendor/*.c battery/vendor/QcomGlink.c -o "$w/host"
"$w/host"
gcc -std=c17 "${flags[@]}" audio/tests/aux_graph.c audio/vendor/*.c -o "$w/aux_graph"
"$w/aux_graph"
sed '/^static NTSTATUS vcmQuery/,/^}/d' audio/auxos/vcm.inc > "$w/vcm_under_test.inc"
gcc -std=c17 "${flags[@]}" -I"$w" audio/tests/aux_pcm.c -o "$w/pcm_native"
"$w/pcm_native"
sed -n '/^static NTSTATUS auxGraph/,/^}/p' audio/auxos/stream.inc > "$w/flow_under_test.inc"
sed '/^#include/d' audio/auxos/pcm.inc >> "$w/flow_under_test.inc"
sed -n '/^static void pcmWorker/,/^}/p' audio/auxos/stream.inc > "$w/worker_under_test.inc"
gcc -std=c17 "${flags[@]}" -I"$w" audio/tests/aux_flow.c audio/vendor/*.c -o "$w/aux_flow"
"$w/aux_flow"
sed -n '/^#define DESKTOP_BUILD/p; /^static NTSTATUS desktopBusy/,$p' audio/auxos/desktop.inc > "$w/desktop_under_test.inc"
gcc -std=c17 "${flags[@]}" -I"$w" audio/tests/desktop_gate.c -o "$w/desktop_gate"
"$w/desktop_gate"
g++ -std=c++17 "${flags[@]}" audio/tests/maps.cpp -o "$w/maps"
"$w/maps"
g++ -std=c++17 -Wno-multichar "${flags[@]}" audio/tests/window.cpp -o "$w/window"
"$w/window"
sed -n '/^#include "permit.h"/,$p' audio/resources.h | sed '$d' > "$w/gate_under_test.inc"
g++ -std=c++17 -Wno-missing-field-initializers "${flags[@]}" -I"$w" audio/tests/boot.cpp -o "$w/boot"
"$w/boot"
g++ -std=c++17 -DAUX_NATIVE -Wno-missing-field-initializers "${flags[@]}" -I"$w" audio/tests/boot.cpp -o "$w/aux_gate"
"$w/aux_gate"
echo "PASS AuxOS single activation per grant and separate L/R grants after two silent passes"
gcc -std=c17 "${flags[@]}" -DY700_AUDIO_MUX battery/tests/unit.c battery/vendor/QcomGlink.c -o "$w/battery"
"$w/battery"
gcc -std=c17 "${flags[@]}" -DY700_AUDIO_MUX audio/tests/coexist.c audio/vendor/Sm8750Gpr.c battery/vendor/QcomGlink.c -o "$w/coexist"
"$w/coexist"
bash battery/tests/host.sh