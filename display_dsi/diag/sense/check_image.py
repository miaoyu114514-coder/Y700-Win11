"""Verify the signed one-shot ARM64 image, entry-point imports and fixed MMIO arguments."""
from pathlib import Path
import sys
import hashlib
import re
import capstone as cs

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "out/adsp-work/tooldeps"))
import pefile

OUT = ROOT / "out/dsi-work/wake-analysis/probe"
ALLOWED = {
    "ntoskrnl.exe": {"ZwClose", "RtlCompareMemory", "ZwDeleteValueKey", "ZwQueryValueKey",
                     "MmMapIoSpaceEx", "KeDelayExecutionThread", "MmUnmapIoSpace",
                     "ZwSetValueKey", "ZwOpenKey", "KeQuerySystemTimePrecise", "RtlInitUnicodeString"},
    "hal.dll": {"KeQueryPerformanceCounter", "KeGetCurrentIrql"},
}


def check(flag, msg):
    if not flag:
        raise ValueError(msg)


def run():
    data = (OUT / "Y700PanelSense.sys").read_bytes()
    pe = pefile.PE(data=data)
    check(pe.FILE_HEADER.Machine == 0xaa64 and pe.OPTIONAL_HEADER.Subsystem == 1, "ARM64 native")
    check(pe.OPTIONAL_HEADER.DATA_DIRECTORY[4].Size > 0 and pe.verify_checksum(), "signature/checksum")
    check(not any((s.Characteristics & 0xa0000000) == 0xa0000000 for s in pe.sections), "W+X")
    check(not hasattr(pe, "DIRECTORY_ENTRY_EXPORT"), "unexpected exports")
    symbols = {d.dll.decode().lower(): {s.name.decode() for s in d.imports} for d in pe.DIRECTORY_ENTRY_IMPORT}
    check(symbols == ALLOWED, f"unexpected imports {symbols}")
    # Re-audit this section when changing compiler, linker or capture logic.
    code = next(s for s in pe.sections if s.Name.startswith(b".text\0"))
    check(hashlib.sha256(code.get_data()).hexdigest() ==
          "0b3c7c6c539cc93ffd5e3dd5b98979bbf47e5281b45d3b4f38d92040cb2011d6",
          "inspect generated machine code again before using a different build")
    md = cs.Cs(cs.CS_ARCH_ARM64, cs.CS_MODE_LITTLE_ENDIAN)
    md.skipdata = True
    ins = list(md.disasm_lite(code.get_data(), code.VirtualAddress))
    barriers = [i for i, (_, _, op, arg) in enumerate(ins) if (op, arg) == ("dsb", "sy")]
    check(len(barriers) == 10, "expected two ordered loads per pin")
    for i in barriers:
        check(any(op == "ldr" and re.fullmatch(r"w\d+, \[x\d+\]", arg)
                  for _, _, op, arg in ins[i+1:i+5]), "review MMIO load")
    check(sum(1 for _, _, op, arg in ins if op == "add" and
              re.fullmatch(r"x(?:8|9|27), x2[1-5], #4", arg)) == 5, "review second word addresses")
    # Constant propagation over the short, loop-unrolled block in the pinned build.
    # The compiler passes the same read-only page protection at each call.
    regs, calls = {}, []
    for pc, _, op, arg in ins:
        if pc >= ins[barriers[0]][0]:
            break
        if op == "mov" and (m := re.fullmatch(r"[wx](\d+), #(0x[0-9a-f]+|\d+)", arg)):
            regs[int(m[1])] = int(m[2], 0)
        elif op == "movk" and (m := re.fullmatch(r"w(\d+), #(0x[0-9a-f]+|\d+), lsl #16", arg)):
            r = int(m[1])
            regs[r] = (regs.get(r, 0) & 65535) | (int(m[2], 0) << 16)
        elif op == "add" and (m := re.fullmatch(r"x0, x25, #(0x[0-9a-f]+|\d+), lsl #12", arg)):
            regs[0] = regs[25] + (int(m[1], 0) << 12)
        elif op == "blr" and arg == "x27":
            calls.append(tuple(regs.get(i) for i in range(3)))
            for i in range(19):
                regs.pop(i, None)
    expect = [(n, 8, 0x202) for n in (0x0f162000, 0x0f1a1000, 0x0f148000, 0x0f149000, 0x0f158000)]
    check(calls == expect, f"unexpected page/size/protection, inspect disassembly {calls}")
    print("ARM64, native, checksum, import allowlist, no W+X, ordered load sites", len(barriers))
    print("Five fixed TLMM windows, eight bytes each, PAGE_READONLY | PAGE_NOCACHE")
    print(f"File bytes {len(data)}, SHA256 {hashlib.sha256(data).hexdigest()}")
    print("Code SHA256", hashlib.sha256(code.get_data()).hexdigest())


if __name__ == "__main__":
    run()
