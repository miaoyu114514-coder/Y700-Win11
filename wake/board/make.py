"""Add only the two lab nodes to an exact local table. No registry access or firmware flashing."""
from pathlib import Path
import os
import hashlib
import json
import struct
import subprocess

ROOT = Path(__file__).resolve().parents[2]
HARDWARE = Path(os.environ.get("Y700_BOARD_INPUT", ROOT / "out/wake-work/input")).resolve()
ORIGINAL = "29a5e611e1e996bcf60c5dbe97250721ff0abbe8be18ec8a6243b8de08f8b804"
WORK = ROOT / "out/wake-work"
DEST = WORK / "wake-board-lab"
IDS = {"bt": (b"YB14", b"Y7WK0001", 0x1ed, 0x11), "pon": (b"YPON", b"Y7WK0002", 0x30a, 0x19)}


def check(ok, why):
    if not ok:
        raise ValueError(why)


def sha(b):
    return hashlib.sha256(b).hexdigest()


def table(b, sig):
    check(b[:4] == sig and len(b) >= 36, "bad header")
    check(len(b) == struct.unpack_from("<I", b, 4)[0] and sum(b) % 256 == 0, "bad ACPI table")


def fragment(b, profile):
    table(b, b"SSDT")
    device, hid, irq, flags = IDS[profile]
    body = b[36:]
    # A compile-time External() may precede Scope(). The base table already defines these devices.
    if body.startswith(b"\xa0"):
        preamble = b"\x00\x15\\._SB_SPMI\x06\x00\x15\\._SB_PMIC\x06\x00"
        check(profile == "pon" and body[1] == len(preamble)+1 and body[2:].startswith(preamble),
              "unrecognized External preamble")
        body = body[2+len(preamble):]
    check(body.startswith(b"\x10") and body[1] >> 6 == 1 and
          (body[1] & 15) + (body[2] << 4) == len(body)-1 and body[3:10] == b"\\_SB_\x5B\x82",
          "one Scope with a single Device expected")
    check(body[10] >> 6 == 1 and (body[10] & 15) + (body[11] << 4) == len(body)-10, "Device size")
    expected = device + b"\x08_HID\x0D" + hid + b"\x00\x08_UID\x00\x08_CCA\x00\x08_S0W\x0a\x03"
    if profile == "pon":
        expected += b"\x08_DEP\x12\x16\x02\\._SB_SPMI\\._SB_PMIC"
    resources = struct.pack("<BHBBI", 0x89, 6, flags, 1, irq) + b"\x79\x00"
    if profile == "bt":
        resources = struct.pack("<BHBII", 0x86, 9, 1, 0x898000, 0x4000) + resources
    expected += b"\x08_CRS\x11" + bytes([len(resources)+3, 10, len(resources)]) + resources
    check(body[12:] == expected, "unapproved lab device or resource")
    return body


def merge(base, features):
    table(base, b"DSDT")
    check(sha(base) == ORIGINAL and len(base) == 36981, "board revision mismatch")
    check(features and set(features) <= set(IDS) and len(features) == len(set(features)), "invalid selection")
    out = bytearray(base)
    for name in features:
        check(IDS[name][0] not in out and IDS[name][1] not in out, "duplicate test device")
        out += fragment((WORK/(name+".aml")).read_bytes(), name)
    struct.pack_into("<I", out, 4, len(out))
    struct.pack_into("<I", out, 24, struct.unpack_from("<I",base,24)[0]+1)
    out[9] = 0
    out[9] = -sum(out) & 255
    table(out,b"DSDT")
    check(out[36:len(base)] == base[36:], "original AML changed")
    return bytes(out)


def run(*args):
    proc = subprocess.run(args, cwd=DEST, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    check(proc.returncode == 0, proc.stdout[-1800:])
    return proc.stdout


def main():
    base = (HARDWARE/"DSDT.aml").read_bytes()
    DEST.mkdir(parents=True,exist_ok=True)
    original_log=run("acpiexec", "-di", "-b", r"evaluate \_SB.PM01._HID", str(HARDWARE/"DSDT.aml"))
    (DEST/"before.log").write_text(original_log,encoding="utf-8")
    def errors(text):
        return [line for line in text.splitlines() if "ACPI Error:" in line or "ACPI Warning:" in line]
    baseline=errors(original_log)
    check(all("Outstanding cache allocations" in msg for msg in baseline), "unexpected base interpreter error")
    check('QCOMF112' in original_log, "missing PM01")
    manifest = {}
    for label,names in (("bt", ["bt"]), ("pon", ["pon"]), ("combined", ["bt","pon"])):
        val = merge(base, names)
        path = DEST/("DSDT-"+label+".aml")
        path.write_bytes(val)
        run("iasl", "-d", path.name)
        text = path.with_suffix(".dsl").read_text(errors="replace")
        cmds=[]
        for n in names:
            name, hid, irq, flags = IDS[n]
            check(text.count("Device (" + name.decode()+")") == 1 and hid.decode() in text, n)
            cmds.extend("evaluate \\_SB."+name.decode()+"."+method for method in ("_HID","_S0W","_CRS"))
        trace=run("acpiexec", "-di", "-b", ";".join(cmds), path.name)
        (DEST/(label+".log")).write_text(trace, encoding="utf-8")
        check(errors(trace)==baseline, "extra ACPICA error or warning")
        check("failed with status" not in trace and "successfully acquired and loaded" in trace,
              "ACPI interpreter failure")
        for n in names:
            check(IDS[n][1].decode() in trace, "wrong identifier")
            dev=IDS[n][0].decode()
            for method in ("_HID","_S0W","_CRS"):
                check("Evaluation of \\_SB."+dev+"."+method+" returned object" in trace,"method failed")
            check(("01 ED 01 00 00 79 00" if n=="bt" else "89 06 00 19 01 0A 03 00 00 79 00")
                  in trace,"resource result differs")
        manifest[label] = dict(devices=names, size=len(val), sha256=sha(val), original_aml_unchanged=True)
        print(label, len(val), "bytes, ACPI interpreter ok")
    (WORK/"board-check.json").write_text(json.dumps(dict(base=ORIGINAL, baseline_acpica_diagnostics=baseline, profiles=manifest), indent=2)+"\n")
    for bad in (base[:-1], base[:-1]+bytes([base[-1]^1]), val):
        try:
            merge(bad, ["bt"])
        except ValueError:
            continue
        raise AssertionError("invalid board accepted")


if __name__ == "__main__":
    main()
