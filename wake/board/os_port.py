"""Share the existing, reviewed HAL callbacks with the KMDF transport; no WDM dispatch code."""
from pathlib import Path
from hashlib import sha256
root = Path(__file__).resolve().parents[2]
target = root/"out/wake-work/obj/w1_host.h"
src = (root/"bt/bthx_driver.c").read_bytes()
if sha256(src).hexdigest() != "477bf2b9094b4b3cd02628f59b420b5ac33ac0aa3a1fb1583446a3d752190f86":
    raise ValueError("The board adapter changed. Review the new HAL before regenerating the W1 bus.")
body = src.decode()
defs = body[body.index("static const uint8_t kBtBdAddr"):body.index("#define BT_TX_SLOTS")]
ops = body[body.index("static uint32_t os_rd32"):body.index("/* ---------------- BthX RX Delivery Helpers")]
if "NTSTATUS startHardware" in ops or "IOCTL" in ops:
    raise ValueError("HAL source range changed")
ops = ops.replace("off + 4u > kRegions[idx].len", "(off & 3u) || off > kRegions[idx].len - 4u")
target.parent.mkdir(exist_ok=True,parents=True)
target.write_text("// Generated from bt/bthx_driver.c, SPDX-License-Identifier: BSD-2-Clause-Patent\n" +
                  defs + "\ntypedef struct { volatile uint8_t *reg[BT_REG_COUNT]; } Y7BtExt;\n" + ops)
