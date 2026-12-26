#!/usr/bin/env bash
set -euo pipefail
cd /tmp/mesa-y700
grep -rn "mrs\b\|ctr_el0\|midr_el1\|dczid_el0\|dc cvac\|dc civac" src/util/ src/freedreno/ | head -n 40
