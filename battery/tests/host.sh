#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
testfile=$(mktemp /tmp/y7-meter.XXXXXXXX)
trap 'rm -f -- "$testfile"' EXIT
gcc -std=c17 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -no-pie \
    battery/tests/unit.c battery/vendor/QcomGlink.c -o "$testfile"
"$testfile"
