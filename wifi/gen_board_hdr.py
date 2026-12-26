# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Generate ErhaiWifiBoard.h for Lenovo Legion Y700 Gen 4 (TB322FU)."""
import hashlib
import json
from pathlib import Path

FW_DIR = Path(r"L:\Y700_MacOS\backups\wifi_fw")
OUT = Path(__file__).resolve().parent / "core" / "ErhaiWifiBoard.h"
NAMES = [
    "amss20.bin",
    "phy_ucode20.elf",
    "aux_ucode20.elf",
    "bdwlan.elf",
    "regdb.bin",
    "qdss_trace_config_v2.cfg",
]


def c_digest(data: bytes) -> str:
    h = hashlib.sha256(data).digest()
    return "{" + ", ".join(f"0x{v:02x}" for v in h) + "}"


def main() -> None:
    amss = (FW_DIR / "amss20.bin").read_bytes()
    lines = [
        "/* SPDX-License-Identifier: BSD-2-Clause-Patent */",
        "#pragma once",
        "#define ERHAI_WIFI_WLAN_EN 16",
        "#define ERHAI_WIFI_SW_CTRL 18",
        "#define ERHAI_WIFI_PERST 102",
        "#define ERHAI_WIFI_CLKREQ 103",
        "#define ERHAI_WIFI_WAKE 104",
        "#define ERHAI_WIFI_BT_SID 5",
        "#define ERHAI_WIFI_BT_PAGE 138",
        "#define ERHAI_WIFI_RAILS(X) \\",
        '    X("vddio", "vreg_l3f_1p8", "ldof3", 5, 0, 3, 1, 1800, 1800, 7) \\',
        '    X("vddio1p2", "vreg_l2f_1p2", "ldof2", 5, 0, 2, 2, 1200, 1200, 7) \\',
        '    X("vddaon", "vreg_s4d_0p85", "smpd4", 3, 4, 0, 3, 876, 1036, 7) \\',
        '    X("vdddig", "vreg_s5f_0p85", "smpf5", 5, 5, 0, 4, 876, 1000, 7) \\',
        '    X("vddrfa1p2", "vreg_s7i_1p2", "smpi7", 8, 7, 0, 5, 1312, 1340, 7) \\',
        '    X("vddrfa1p8", "vreg_s3g_1p8", "smpg3", 6, 3, 0, 6, 1864, 2000, 4) \\',
        '    X("vdda-phy", "vreg_l1f_0p88", "ldof1", 5, 0, 1, 0, 880, 920, 7) \\',
        '    X("vdda-pll", "vreg_l3g_1p2", "ldog3", 6, 0, 3, 0, 1200, 1256, 7)',
        f"#define ERHAI_WIFI_AMSS_SIZE {len(amss)}",
        f"#define ERHAI_WIFI_AMSS_DIGEST {c_digest(amss)}",
        f"#define ERHAI_WIFI_SBL_DIGEST {c_digest(amss[:524288])}",
    ]
    imgs = []
    for n in NAMES:
        b = (FW_DIR / n).read_bytes()
        imgs.append("    {" + f"{json.dumps(n)}, {len(b)}, {c_digest(b)}" + "},")
    lines.append("#define ERHAI_WIFI_IMAGES \\\n" + " \\\n".join(imgs))
    OUT.write_text("\n".join(lines) + "\n", encoding="ascii")
    print(f"Wrote {OUT} ({OUT.stat().st_size} bytes)")


if __name__ == "__main__":
    main()
