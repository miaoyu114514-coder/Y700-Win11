"""Verify selected ARM64 control-flow and operand evidence in the archived .401 file.
Offline, Capstone 5. No patching, no hardware access. This is a static check only.
"""
import json
from pathlib import Path
import struct
import sys

import capstone as cs

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import build
from build import require
from trace_401 import CLOCKS, RCG, GUID, KMS

# Pin the actual image, the PE sections and the instructions shaping the decision.
CALLS = {
    "named_board_resources": [(0x1a5f5c, 0x17a3e8), (0x1a5f6c, 0x1a4bf8),
                              (0x1a4c28, 0x17abb0), (0x1a4c48, 0x17abb0),
                              (0x17add8, 0x179a30), (0x17adf0, 0x17a6a8), (0x17a794, 0x1784a8)],
    "wake": [(0x19ffa0, 0x03d210), (0x03d6d4, 0x1542d0), (0x1a0050, 0x03d210),
             (0x1a00a4, 0x19f768), (0x1a0120, 0x19c8b8)],
    "PPS": [(0x19f9e4, 0x1a1648), (0x1a1680, 0x1a1688), (0x1a16e0, 0x19f098),
            (0x19f47c, 0x03c798), (0x03c8cc, 0x0feff8), (0x03c8f8, 0x101908)],
    "GET_POWER_MODE": [(0x19c994, 0x19e748), (0x19e824, 0x175e98), (0x19e87c, 0x135718),
                       (0x19ead4, 0x03c478), (0x19eaf4, 0x1a0988), (0x03c4e4, 0x0fec68),
                       (0x0fee24, 0x0fea30), (0x03c578, 0x03d0f0), (0x03c5a8, 0x0feff8),
                       (0x03c5d0, 0x101908), (0x03c5e4, 0x0fef30), (0x03c600, 0x0ffcd0),
                       (0x03c69c, 0x03d210), (0x03c6f0, 0x03d070)],
    "poll": [(0x0ff03c, 0x1544c0), (0x101944, 0x0fff80), (0x1019f8, 0x1564e8),
             (0x101a28, 0x1564e8), (0x101a50, 0x155a68)],
    "IRQ": [(0x19ce04, 0x03cd58), (0x03cf88, 0x156590), (0x03cf94, 0x1564e8),
            (0x03cfa4, 0x155a68), (0x03d58c, 0x156080), (0x03d5ac, 0x155e78)],
    "internal_log": [(0x03c64c, 0x045820), (0x045858, 0x0456d8)],
    "clock": [(0x184f8c, 0x13d268), (0x185040, 0x1844e0)],
}
# Branch target immediates below are relative to the image base (RVA).
SITES = {
    "board_resource_match": {
        0x1a5f24: "add x19, x8, #0x930", 0x1a4c1c: "mov w4, #1",
        0x1a4c24: "mov w1, #0x40", 0x1a4c38: "mov w4, #2",
        0x17adc8: "mov w3, #1", 0x17adcc: "mov w2, #0",
        0x17adf8: "cbz x26, #0x17b098", 0x179a6c: "cmp w10, #0x2c",
        0x17a784: "mov w2, #0x20", 0x17a798: "cbz w0, #0x17a7b0",
    },
    "host_reset": {
        0x19ff9c: "mov w1, #0xa", 0x15430c: "ldr w21, [x8, #0x11c]",
        0x154324: "str w3, [x8, #0x118]", 0x154338: "ldr w9, [x9, #8]",
        0x154370: "str wzr, [x8, #0x118]", 0x154380: "str w21, [x8, #0x11c]",
        0x1543cc: "str w3, [x8, #0x1ec]", 0x1543dc: "str wzr, [x8, #0x1ec]",
    },
    "pps_returns": {
        0x1a1668: "mov w8, #0x81", 0x1a1670: "mov w8, #0xa", 0x1a1678: "mov w3, #0",
        0x19f0f0: "mov w19, w5", 0x19f24c: "tst w19, #0x40",
        0x19f260: "csel w8, wzr, w28, ne", 0x19f264: "stp w8, w28, [sp, #0x6c]",
        0x19f268: "ubfx w8, w19, #8, #1", 0x03c7f4: "cbnz w8, #0x3cbc4",
        0x03c8e0: "mov w1, #1", 0x03c8f4: "csel x2, x23, xzr, ne",
        0x03c900: "cbz w19, #0x3ca64", 0x19f510: "str w23, [sp, #0x18]",
        0x19f52c: "mov w1, #0x12",
    },
    "read_flags_and_descriptor": {
        0x19c984: "orr w7, w8, #0x10", 0x19c988: "mov w2, #6",
        0x19c9dc: "mov w1, #0x15", 0x19e7a8: "mov w19, w7",
        0x19e820: "mov w1, #0", 0x175f28: "mov x21, #0", 0x175f60: "mov x4, x21",
        0x19e884: "lsl w9, w0, #2", 0x19e8cc: "tst w19, #0x40",
        0x19e8dc: "csel w8, wzr, w9, ne", 0x19e8e0: "stp w8, w9, [sp, #0x4c]",
        0x0fedf4: "mov x8, #0x100000001", 0x0fedf8: "stur x8, [sp, #0x4c]",
        0x0feaac: "ldr w8, [x19, #8]", 0x0feab8: "orr w8, w9, w8, lsl #5",
        0x0feabc: "strb w8, [x10, #3]", 0x15454c: "str w8, [x9, #0x90]",
    },
    "read_wait": {
        0x03c52c: "add x20, x19, #0x2c", 0x03c574: "cset w2, eq",
        0x03d12c: "cbz w20, #0x3d138", 0x03d138: "cbz w8, #0x3d150",
        0x03c5b8: "mov w1, #1", 0x03c5cc: "csel x2, x20, xzr, ne",
        0x03c5d8: "cbnz w22, #0x3c5ec", 0x101978: "cbz x19, #0x101a5c",
        0x1019f4: "mov w19, #0x80c", 0x101a00: "tst w8, w23",
        0x101a04: "b.ne #0x101a48", 0x101a38: "b.lt #0x101a00",
        0x101a44: "b #0x101ae4", 0x101a54: "mov w19, #0",
        0x1a0990: "cmp w0, #0x80c", 0x1a0998: "mov w0, #6",
    },
    "retry_and_busy_recovery": {
        0x19ea58: "mov w23, #2", 0x19ea88: "ldr w8, [x21, #0x1dc]",
        0x19ea94: "cmp w8, #2", 0x19ea98: "csel w22, w23, w8, ls",
        0x19eaec: "and w8, w8, #0xfffffffe", 0x19eb04: "cbnz w8, #0x19eacc",
        0x03c4d4: "tbz w8, #0, #0x3c4ec", 0x0ffd0c: "and w8, w8, #0xffffe07f",
        0x0ffd30: "tst w8, #3", 0x153ed8: "ldr w11, [x8, #8]",
        0x03c604: "cbz w22, #0x3c6b4", 0x03c60c: "cbz w8, #0x3c6b4",
        0x03c694: "mov w1, #0xa", 0x03c648: "mov w0, #0x26a",
        0x0ffd34: "b.eq #0xffd40", 0x03c644: "mov w1, w22",
        0x045844: "mov w0, #1", 0x045764: "mov x10, #0x8000000000",
        0x0457f0: "stp w26, w25, [x20, #0x10]", 0x0457fc: "stp w22, w27, [x20, #0x20]",
    },
    "irq_status_and_ack": {
        0x19ff6c: "mov w28, #8", 0x1a0048: "mov w1, #7", 0x1a004c: "str w28, [sp, #0x30]",
        0x153e90: "mov x0, #0x2000", 0x0fff8c: "and w10, w0, #1",
        0x156520: "ldr w11, [x8, #0x110]", 0x156530: "and w10, w11, #1",
        0x15654c: "tst w11, #0x100000", 0x155b4c: "str w9, [x8, #0x110]",
        0x1565d0: "tst w11, #2", 0x19cdf8: "ldr x0, [x19, #0x18]",
        0x19ce00: "mov w1, #6", 0x03cfa0: "and w1, w9, w8",
    },
    "clock_and_timing": {
        0x13d2bc: "mov x11, #0x58", 0x184514: "ldr w8, [x0, #0x54]",
        0x184520: "ldr w19, [x21]", 0x184524: "tst w19, #0xf0",
        0x18452c: "tbnz w19, #0, #0x184568", 0x184598: "ldp w5, w6, [x21]",
        0x18459c: "mov w4, w19", 0x1845a8: "mov w1, #0x11",
        0x11a704: "mov w1, #0x1c", 0x117ddc: "mul w8, w9, w8",
        0x117de0: "add w5, w8, #1", 0x117e28: "mov w1, #0x21",
    },
}


def verify(data=None):
    if data is None:
        data = (build.GPU / "01-Adreno830/qcdxkm8750.sys").read_bytes()
    require(build.digest(data) == build.KMD, "unrecognized KMD")
    nt, = struct.unpack_from("<I", data, 60)
    require(data[nt:nt+6] == b"PE\0\0\x64\xaa", "expected ARM64 PE")
    count, = struct.unpack_from("<H", data, nt+6)
    size, = struct.unpack_from("<H", data, nt+20)
    sections = [struct.unpack_from("<III", data, nt+24+size+40*i+12) for i in range(count)]

    def read(rva, n):
        for base, length, offset in sections:
            if base <= rva and rva + n <= base + length:
                return data[offset+rva-base:offset+rva-base+n]
        raise ValueError(f"unmapped RVA {rva:x}")

    md = cs.Cs(cs.CS_ARCH_ARM64, cs.CS_MODE_LITTLE_ENDIAN)

    def op(pc):
        _, _, name, operands = next(md.disasm_lite(read(pc, 4), pc))
        return f"{name} {operands}"

    for pairs in CALLS.values():
        for src, dst in pairs:
            want = "b" if src == 0x1a1680 else "bl"
            require(op(src) == f"{want} #{hex(dst)}", f"call mismatch {src:x}")
    for sites in SITES.values():
        for pc, want in sites.items():
            require(op(pc) == want, f"unexpected site {pc:x} {op(pc)}")
    ops = struct.unpack("<23i", read(0x3d920, 92))
    dispatch = {i: hex(0x3d6e0 + 4*ops[i-1]) for i in (7, 8, 9, 10)}
    require(list(dispatch.values()) == ["0x3d574", "0x3d594", "0x3d538", "0x3d6d4"], "dispatch table")
    for pc, guid in [(0x34b2d8, RCG), (0x34f3f8, GUID), (0x343a68, KMS)]:
        require(read(pc, 16) == guid, f"WPP GUID {pc:x}")
    flags = [x | 0x10 for x in struct.unpack("<II", read(0x34f408, 8))]
    require(flags == [0x1010, 0x2010] and read(0x34f410, 1) == b"\x0a", "GET_POWER_MODE flags")
    for i, (name, addr) in CLOCKS.items():
        item = read(0x378b60 + (i-1)*0x58, 0x58)
        require(item.split(b"\0")[0].decode() == f"disp_cc_mdss_{name}_clk" and
                struct.unpack_from("<I", item, 0x40)[0] == i and
                struct.unpack_from("<I", item, 0x54)[0] == addr, f"RCG {name}")
    return dict(kmd_sha256=build.KMD, read_flags=list(map(hex, flags)), dispatch=dispatch,
                call_sites={k: [f"{a:#x} -> {b:#x}" for a, b in v] for k, v in CALLS.items()},
                sites={g: {hex(pc): op(pc) for pc in d} for g, d in SITES.items()},
                scope="Offline static evidence only. No dynamic branch counts or electrical measurements.")


if __name__ == "__main__":
    print(json.dumps(verify(), indent=2))
