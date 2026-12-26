#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"/../out/adsp-work
tool=osslsigncode
if [[ -x signcheck/tools/usr/bin/osslsigncode ]]; then tool=signcheck/tools/usr/bin/osslsigncode; fi
mkdir -p signcheck
openssl x509 -inform DER -in ../wifi-work/Y700Wifi-Test.cer -out signcheck/local.pem
for dir in PIL-guard TrEE-diagnostic; do
    for f in "$dir"/*.sys "$dir"/*.cat; do
        echo "Embedded: $f"
        "$tool" verify -CAfile signcheck/local.pem -in "$f" >"signcheck/$(basename "$f").log"
        tail -n1 "signcheck/$(basename "$f").log"
    done
    echo "Catalog match: $dir"
    "$tool" verify -CAfile signcheck/local.pem -catalog "$dir"/*.cat -in "$dir"/*.sys >"signcheck/$dir.log"
    tail -n1 "signcheck/$dir.log"
done
