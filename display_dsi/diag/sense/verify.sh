#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../../.."
out=out/dsi-work/wake-analysis/probe
tool=out/adsp-work/signcheck/tools/usr/bin/osslsigncode
if [[ ! -x $tool ]]; then tool=osslsigncode; fi
openssl x509 -inform DER -in out/wifi-work/Y700Wifi-Test.cer -out "$out/test-root.pem"
"$tool" verify -CAfile "$out/test-root.pem" -in "$out/Y700PanelSense.sys" > "$out/signcheck.txt"
tail -n 3 "$out/signcheck.txt"
llvm-objdump -d --no-show-raw-insn "$out/Y700PanelSense.sys" > "$out/sense-arm64.txt"
llvm-readobj --coff-imports --file-headers "$out/Y700PanelSense.sys" > "$out/sense-pe.txt"
