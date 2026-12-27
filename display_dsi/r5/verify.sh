#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
out=out/dsi-work/r5/build
tool=out/adsp-work/signcheck/tools/usr/bin/osslsigncode
if [[ ! -x $tool ]]; then tool=osslsigncode; fi
openssl x509 -inform DER -in out/wifi-work/Y700Wifi-Test.cer -out "$out/test-root.pem"
for bin in qcdxkm8750.sys Y700R5Epoch.exe; do
    "$tool" verify -CAfile "$out/test-root.pem" -in "$out/$bin" > "$out/$bin.signcheck.txt"
    tail -n 3 "$out/$bin.signcheck.txt"
    llvm-readobj --coff-imports --file-headers "$out/$bin" > "$out/$bin.pe.txt"
done
llvm-objdump -d -j .r5code --no-show-raw-insn "$out/qcdxkm8750.sys" > "$out/panel-arm64.txt"
llvm-objdump -d --no-show-raw-insn "$out/Y700R5Epoch.exe" > "$out/epoch-arm64.txt"
