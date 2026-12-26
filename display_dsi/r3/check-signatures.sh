#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"/../..
tool=out/adsp-work/signcheck/tools/usr/bin/osslsigncode
if [[ ! -x $tool ]]; then tool=osslsigncode; fi
out=out/dsi-work/r3
openssl x509 -inform DER -in out/wifi-work/Y700Wifi-Test.cer -out "$out/test-root.pem"
verify(){
    "$tool" verify -CAfile "$out/test-root.pem" "$@" | tail -n 3
}
verify -in "$out/Bright/Y700AuxBright.sys"
verify -in "$out/Bright/y700auxbright.cat"
verify -catalog "$out/Bright/y700auxbright.cat" -in "$out/Bright/Y700AuxBright.sys"
