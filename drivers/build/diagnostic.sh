#!/usr/bin/env bash
# Build after the test certificate and EFI have been created. Does not re-sign any driver.
set -euo pipefail
cd "$(dirname "$0")/../.."
kit="${Y700_WDK:-$(wslpath -u "$(cmd.exe /c echo %USERPROFILE% | tr -d '\r')")/.nuget/y700-wdk-26100/arm/c}"
msvc=${MSVC_INCLUDE:-/mnt/c/Program Files/Microsoft Visual Studio/18/Community/VC/Tools/MSVC/14.52.36418/include}
inc="$kit/Include/10.0.26100.0"
work=out/drivers-work
python3 - <<'PY'
from pathlib import Path
from hashlib import sha1,sha256
w=Path("out/drivers-work")
s=w/"stage"
cert=sha1((s/"Y700-Test.cer").read_bytes()).digest()
efi=sha256((s/"Boot/Y7Drivers.efi").read_bytes()).hexdigest().upper()
(w/"check.inc").write_text(
    'static BYTE certId[]={'+','.join(map(str,cert))+'};\n'
    '#define CERT_ID L"'+cert.hex().upper()+'"\n'
    '#define TEST_EFI L"'+efi+'"\n')
PY
clang --target=aarch64-pc-windows-msvc -std=c17 -ffreestanding -nostdinc -O2 -Wall -Wextra -Werror \
    -isystem "$(clang -print-resource-dir)/include" -isystem "$inc/shared" -isystem "$msvc" -I"$work" \
    -D_ARM64_ -DARM64 -D_WIN32_WINNT=0x0a00 -DUNICODE -D_UNICODE \
    -isystem "$inc/um" -isystem "$inc/ucrt" -fno-stack-protector \
    -c drivers/tools/Y700Check.c -o "$work/check.obj"
lld-link /nodefaultlib /machine:arm64 /brepro /dynamicbase /nxcompat /opt:ref /opt:icf \
    /subsystem:windows /entry:entry /release /manifest:embed "/manifestuac:level='requireAdministrator' uiAccess='false'" \
    /out:"$work/stage/Y700Check.exe" /libpath:"$kit/um/arm64" "$work/check.obj" \
    kernel32.lib user32.lib cfgmgr32.lib advapi32.lib setupapi.lib crypt32.lib ntdll.lib
