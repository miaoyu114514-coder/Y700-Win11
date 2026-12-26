#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
w=out/audio-work
variant=${1:-}
extra=(-DTEST_MUTED)
if [[ $variant == aux ]];then w=out/audio-work/auxos;extra=(-DTEST_MUTED -DAUX_NATIVE);fi
if [[ $variant == pair ]];then w=out/audio-work/stereo-0116;fi
if [[ ${1:-} == probe ]];then w=out/audio-work/probe;extra=(-DID_ONLY);fi
if [[ ${1:-} == speaker ]];then w=out/audio-work/speaker-only;fi
mkdir -p "$w"/stage/{Battery,Speaker}
if [[ -n "${Y700_ACF:-}" || -n "${Y700_ACDB:-}" ]]; then
    python3 -B audio/profiles.py
else
    mkdir -p out/audio-work
    cp audio/auxos/profile.inc out/audio-work/profile.inc
fi
kit="${Y700_WDK:-$(wslpath -u "$(cmd.exe /c echo %USERPROFILE% | tr -d '\r')")/.nuget/y700-wdk-26100/arm/c}"
msvc=${MSVC_INCLUDE:-/mnt/c/Program Files/Microsoft Visual Studio/18/Community/VC/Tools/MSVC/14.52.36418/include}
inc="$kit/Include/10.0.26100.0"
flags=(--target=aarch64-pc-windows-msvc -std=c17 -ffreestanding -fms-extensions -nostdinc -O2 -gcodeview -g -Wall -Wextra -Werror
    -isystem "$(clang -print-resource-dir)/include" -isystem "$inc/shared" -isystem "$msvc" -isystem "$inc/ucrt"
    -D_ARM64_ -DARM64 -D_WIN32_WINNT=0x0a00 -DNTDDI_VERSION=0x0a00000e -DUNICODE -D_UNICODE)
flags+=("${extra[@]}" -Iout/audio-work -DY700_ROOT -DY700_AUDIO_MUX -I"$w" -Iaudio/vendor)
if [[ $variant != pair && $variant != aux ]];then
clang "${flags[@]}" -isystem "$inc/um" -fno-stack-protector -c audio/register.c -o "$w/register.obj"
lld-link /nodefaultlib /machine:arm64 /brepro /dynamicbase /nxcompat /opt:ref /opt:icf /subsystem:console /entry:entry \
    /manifest:embed "/manifestuac:level='requireAdministrator' uiAccess='false'" /release /out:"$w/stage/RegisterSpeaker.exe" \
    /libpath:"$kit/um/arm64" "$w/register.obj" kernel32.lib cfgmgr32.lib setupapi.lib advapi32.lib
fi
clang "${flags[@]}" -isystem "$inc/um" -fno-stack-protector -c audio/tests/wasapi.c -o "$w/silence.obj"
lld-link /nodefaultlib /machine:arm64 /brepro /dynamicbase /nxcompat /opt:ref /subsystem:console /entry:entry \
  /release /out:"$w/SilentCheck.exe" /libpath:"$kit/um/arm64" "$w/silence.obj" kernel32.lib ole32.lib uuid.lib /libpath:"$kit/Lib/10.0.26100.0/km/arm64" libcntpr.lib
if [[ ${1:-} == silent ]];then exit 0;fi
kernel=(-DKERNEL -D_KERNEL_MODE -DKMDF_VERSION_MAJOR=1 -DKMDF_VERSION_MINOR=33 -Xclang -cfguard -funwind-tables
  -fstack-protector-strong -isystem "$inc/km" -isystem "$kit/Include/wdf/kmdf/1.33" -DACX_VERSION_MAJOR=1 -DACX_VERSION_MINOR=1
  -isystem "$inc/km/acx/km/1.1" -isystem "$inc/um")
if [[ ${1:-} == speaker || $variant == aux ]];then
    clang "${flags[@]}" "${kernel[@]}" -c audio/speaker.c -o "$w/speaker.obj"
    clang++ "${flags[@]}" -std=c++17 -fno-exceptions -fno-rtti "${kernel[@]}" -c audio/board.cpp -o "$w/board.obj"
    for src in Sm8750Gpr Sm8750AudioReach AudioSequence; do
        clang "${flags[@]}" "${kernel[@]}" -c "audio/vendor/$src.c" -o "$w/$src.obj"
    done
    exit 0
fi
clang++ "${flags[@]}" -std=c++17 -fno-exceptions -fno-rtti "${kernel[@]}" -c audio/board.cpp -o "$w/board.obj"
if [[ ${1:-} == probe ]];then
    clang "${flags[@]}" "${kernel[@]}" -c audio/speaker.c -o "$w/speaker.obj"
    exit 0
fi
for src in battery/driver battery/engine battery/vendor/QcomGlink audio/vendor/Sm8750Gpr audio/vendor/Sm8750AudioReach audio/vendor/AudioSequence audio/speaker; do
    if [[ $variant == pair && $src == battery/* ]];then continue;fi
    clang "${flags[@]}" "${kernel[@]}" -c "$src.c" -o "$w/${src##*/}.obj"
done
mkdir -p "$w/stage/Wifi"
python3 -B audio/wifi_variant.py "$w"
clang++ "${flags[@]}" -std=c++17 -fno-exceptions -fno-rtti "${kernel[@]}" -c audio/window.cpp -o "$w/window.obj"
clang "${flags[@]}" -Iaudio -Iwifi/compat -Iwifi -Iwifi/core -D_KERNEL_MODE -DNDIS_MINIPORT_DRIVER=1 -DNDIS630_MINIPORT=1 -DNDIS_SUPPORT_NDIS630=1 -Xclang -cfguard -funwind-tables -fstack-protector-strong -isystem "$inc/km" -Wno-unused-parameter -c "$w/wifi_audio.c" -o "$w/wifi_audio.obj"
