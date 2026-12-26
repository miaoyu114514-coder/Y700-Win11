#!/usr/bin/env bash
set -euo pipefail
sed -n '1,65p' /tmp/mesa-y700/src/freedreno/ir3/ir3_lexer.l
