#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."

PIANO="out/WOA-Driver-Piano/PianoA830"
KLIBC="out/WOA-Driver-Piano/PianoWcn7860/klibc.c"
WORK="out/gpu-work"
OBJ="$WORK/obj"
STAGE="$WORK/stage"
KIT="${Y700_WDK:-$(wslpath -u "$(cmd.exe /c echo %USERPROFILE% | tr -d '\r')")/.nuget/y700-wdk-26100/arm/c}"
MSVC="${MSVC_INCLUDE:-/mnt/c/Program Files/Microsoft Visual Studio/18/Community/VC/Tools/MSVC/14.52.36418/include}"
INC="$KIT/Include/10.0.26100.0"

mkdir -p "$OBJ" "$STAGE"

llvm-dlltool -m arm64 -d "$PIANO/ntoskrnl.def" -l "$WORK/ntoskrnl.lib"

CF=(
  --target=aarch64-pc-windows-msvc -c -nostdinc
  -isystem "$PIANO/win_shim"
  -ffreestanding -fno-stack-protector -mno-stack-arg-probe -mgeneral-regs-only -mstrict-align -O2 -w
  -Igpu
  -I"$PIANO/src/adreno830"
  -I"$PIANO/src/adreno830/platform/sm8750"
  -I"$PIANO/src/kits/AdrenoPM4"
  -I"$PIANO/src/kits/ArmSmmu4K"
  -I"$PIANO/src"
)
CXXF=("${CF[@]}" -std=c++17 -fno-exceptions -fno-rtti -fno-threadsafe-statics -DKERNEL=1)

# 1. Embedded Y700 Gen 4 GPU firmware (gen80000_gmu, sqe, aqe, Lenovo OEM zap)
clang --target=aarch64-pc-windows-msvc -c gpu/Y700GpuFw.S -o "$OBJ/Y700GpuFw.obj"

# 2. klibc + platform + kits (C)
C_SRCS=(
  "$KLIBC"
  "$PIANO/src/adreno830/platform/sm8750/Sm8750GpuPower.c"
  "$PIANO/src/adreno830/platform/sm8750/Sm8750Rpmh.c"
  "$PIANO/src/adreno830/platform/sm8750/Sm8750Scm.c"
  "$PIANO/src/adreno830/platform/sm8750/Sm8750SocInfo.c"
  "$PIANO/src/adreno830/platform/sm8750/Sm8750AossQmp.c"
  "$PIANO/src/adreno830/platform/sm8750/Sm8750Llcc.c"
  "$PIANO/src/adreno830/platform/sm8750/Sm8750Tsens.c"
  "$PIANO/src/kits/AdrenoPM4/AdrenoPM4.c"
  "$PIANO/src/kits/ArmSmmu4K/ArmSmmu4K.c"
  "$PIANO/src/kits/ArmSmmu4K/ArmSmmu4KAudit.c"
  "$PIANO/src/kits/ArmSmmu4K/ArmSmmu4KContext.c"
  "$PIANO/src/kits/ArmSmmu4K/ArmSmmu4KLive.c"
  "$PIANO/src/kits/ArmSmmu4K/ArmSmmu4KMmio.c"
  "$PIANO/src/kits/ArmSmmu4K/ArmSmmu4KPaged.c"
  "$PIANO/src/kits/ArmSmmu4K/ArmSmmu4KProgram.c"
  "$PIANO/src/kits/ArmSmmu4K/ArmSmmu4KStreams.c"
  "$PIANO/src/kits/ArmSmmu4K/ArmSmmu4KTableMemory.c"
)

# 3. Core Adreno 830 C++ sources (excluding NativeAdrenoPublish.cpp & NativeAdrenoAccelerator.cpp which Y700A830Win.cpp replaces)
CXX_SRCS=(
  "gpu/Y700A830Win.cpp"
  "$PIANO/src/adreno830/NativeAdrenoUserClient.cpp"
  "$PIANO/src/adreno830/NativeAdrenoSubmit.cpp"
  "$PIANO/src/adreno830/NativeAdrenoRing.cpp"
  "$PIANO/src/adreno830/NativeAdrenoVm.cpp"
  "$PIANO/src/adreno830/NativeAdrenoMemory.cpp"
  "$PIANO/src/adreno830/NativeAdrenoCpu.cpp"
  "$PIANO/src/adreno830/NativeAdrenoSmmuMemory.cpp"
  "$PIANO/src/adreno830/NativeAdrenoSmmuContext.cpp"
  "$PIANO/src/adreno830/NativeAdrenoGmuContext.cpp"
  "$PIANO/src/adreno830/NativeAdrenoGpuContext.cpp"
  "$PIANO/src/adreno830/NativeAdrenoGmuMemory.cpp"
  "$PIANO/src/adreno830/NativeAdrenoTimer.cpp"
  "$PIANO/src/adreno830/NativeAdrenoPwrup.cpp"
  "$PIANO/src/adreno830/NativeAdrenoFirmware.cpp"
  "$PIANO/src/adreno830/NativeAdrenoFirmwareDefaults.cpp"
  "$PIANO/src/adreno830/NativeAdrenoSha256.cpp"
  "$PIANO/src/adreno830/NativeAdrenoKernelTime.cpp"
  "$PIANO/src/adreno830/Adreno830Status.cpp"
  "$PIANO/src/adreno830/Adreno830Start.cpp"
  "$PIANO/src/adreno830/A830Smmu.cpp"
  "$PIANO/src/adreno830/A830GmuFirmware.cpp"
  "$PIANO/src/adreno830/A830Gmu.cpp"
  "$PIANO/src/adreno830/A830Votes.cpp"
  "$PIANO/src/adreno830/A830Hfi.cpp"
  "$PIANO/src/adreno830/A830Cp.cpp"
  "$PIANO/src/adreno830/A830Zap.cpp"
  "$PIANO/src/adreno830/A830Irq.cpp"
  "$PIANO/src/adreno830/A830Fence.cpp"
  "$PIANO/src/adreno830/A830SelfTest.cpp"
  "$PIANO/src/adreno830/A830PowerState.cpp"
  "$PIANO/src/adreno830/A830Recovery.cpp"
  "$PIANO/src/adreno830/A830Dcvs.cpp"
)

pids=()
for src in "${C_SRCS[@]}"; do
  base="$(basename "$src" .c)"
  clang "${CF[@]}" "$src" -o "$OBJ/$base.obj" &
  pids+=($!)
done
for src in "${CXX_SRCS[@]}"; do
  base="$(basename "$src" .cpp)"
  clang++ "${CXXF[@]}" "$src" -o "$OBJ/$base.obj" &
  pids+=($!)
done
for p in "${pids[@]}"; do wait "$p"; done

echo "Compiled Y700A830 kernel objects successfully."

# 4. User-mode ARM64 GPU Probe & PM4 Hardware Test Tool (Y700A830Ctl.exe)
UFLAGS=(
  --target=aarch64-pc-windows-msvc -ffreestanding -fms-extensions -nostdinc -O2 -fno-stack-protector
  -I"$PIANO/src/adreno830" -I"$PIANO/src/kits/AdrenoPM4"
  -isystem "$(clang -print-resource-dir)/include"
  -isystem "$INC/shared" -isystem "$INC/um" -isystem "$INC/ucrt" -isystem "$MSVC"
  -D_ARM64_ -DARM64 -D_WIN32_WINNT=0x0a00 -DUNICODE -D_UNICODE
  -Wno-unused-parameter -Wno-pragma-pack
)
clang++ "${UFLAGS[@]}" -x c++ -std=c++17 -fno-exceptions -fno-rtti -c gpu/Y700A830Ctl.c -o "$WORK/Y700A830Ctl.obj"
clang "${UFLAGS[@]}" -std=c17 -c "$PIANO/src/kits/AdrenoPM4/AdrenoPM4.c" -o "$WORK/AdrenoPM4_um.obj"

lld-link /nodefaultlib /machine:arm64 /brepro /dynamicbase /nxcompat /opt:ref /opt:icf \
  /subsystem:console /entry:mainCRTStartup /release \
  /out:"$STAGE/Y700A830Ctl.exe" \
  /libpath:"$KIT/um/arm64" \
  "$WORK/Y700A830Ctl.obj" "$WORK/AdrenoPM4_um.obj" kernel32.lib user32.lib

echo "Compiled Y700A830 objects and Y700A830Ctl.exe successfully."
ls -lh "$STAGE/Y700A830Ctl.exe"
