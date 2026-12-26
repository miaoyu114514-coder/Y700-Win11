#!/usr/bin/env bash
# Run in the scratch VM folder. On PE without a mounted result drive,
# verify the fixed 800x600 console output of the in-guest automated verifier.
set -euo pipefail
work=$1
[[ -f VMTEST.Y7 && -s peer.log && "$PWD" == /tmp/y7-battery.* ]]
cp peer.log "$work/peer.log"
grep -Fq 'GET 9 48 4 7500' peer.log
if mdir -i output.img ::/vm.log >/dev/null 2>&1; then
    mtype -i output.img ::/vm.log > "$work/battery.log"
    mtype -i output.img ::/setup.log > "$work/battery-setup.log" || true
    for expect in 'cert=0' 'started=1 problem=0' 'BattC tag=1 capacity=7300 power=2' 'Windows percent=73 AC=0' \
      'BattC tag=1 capacity=7400 power=5' 'Windows percent=74 AC=1' 'valid=0' 'BattC tag=2 capacity=7500 power=5' \
      'Windows percent=75 AC=1' Y7BAT-VM-END; do
        grep -aFq "$expect" "$work/battery.log" || { echo "Missing $expect"; exit 1; }
    done
    echo 'PASS: guest log checked'
    exit 0
fi
# Reference: the 12 lines from the "Y700 battery integration results" title
# through "ALL PASS" in verify.c, rendered by the stock English 26100 PE.
for f in frame*.ppm; do
    [[ -s "$f" ]] || continue
    digest=$(convert "$f" -crop 512x192+8+355 -depth 8 rgb:- | sha256sum | cut -d' ' -f1)
    if [[ $digest == 4aee028d228ef6b1c5b1a707cdf7837ea77052aad65250d3e273b0076ad6ab68 ]]; then
        convert "$f" "$work/VM-PASS.png"
        echo "PASS: in-guest verify.exe results, 10/10 checks. Console screenshot VM-PASS.png ($f). No external log volume." | tee "$work/battery.log"
        exit 0
    fi
done
echo 'No verified result. Inspect the VM console frames.' >&2
exit 1
