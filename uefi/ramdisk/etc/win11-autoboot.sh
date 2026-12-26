#!/bin/sh
# Auto-boot Windows 11 from sda17 via AuxiliaryOS bootmgrd
i=0
while [ "$i" -lt 15 ]; do
    if /bin/busctl --timeout 5000 call /system/bootmgr Boot '{"id":"windows:sda17"}' >/tmp/win11-autoboot.log 2>&1; then
        exit 0
    fi
    i=$((i + 1))
    /bin/sleep 1
done
exit 0
