#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"/../../out/adsp-work/TrEE-0008
tool=osslsigncode
if [[ -x ../signcheck/tools/usr/bin/osslsigncode ]]; then tool=../signcheck/tools/usr/bin/osslsigncode; fi
openssl x509 -inform DER -in ../../wifi-work/Y700Wifi-Test.cer -out signer.pem
for ext in sys cat; do
    "$tool" verify -CAfile signer.pem -in driver/*."$ext" > "$ext.log"
    tail -n1 "$ext.log"
done
"$tool" verify -CAfile signer.pem -catalog driver/*.cat -in driver/*.sys > member.log
tail -n1 member.log
