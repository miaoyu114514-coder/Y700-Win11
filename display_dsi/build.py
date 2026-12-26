"""Reproduce the TB322FU .401 _ROM overlay from the paired local inputs. Offline only."""
import argparse
import difflib
import hashlib
from pathlib import Path
import re
import struct
import xml.etree.ElementTree as ET
import zipfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
OUT = ROOT / "out"
AUX = OUT / "auxos-y700"
GPU = OUT / "y700-adreno830-401"
OEM = ROOT / "inspect_addon/extracted/Panel_elden_nt36523_csot_3k_dsc_video_panel.xml.raw"
ORIGINAL = "8467296c4527bd33996b66cc3d5e5a244173a260f36685f0a5d076ee5e8f161e"
FIRMWARE = "8759cfc8d077c708fe614da2c5ff381fb3c04c2d82f918417df8fd9100273d45"
DP_FIRMWARE = "29a5e611e1e996bcf60c5dbe97250721ff0abbe8be18ec8a6243b8de08f8b804"
KMD = "5949e773db2d1c6d43f15d05b6b8c76002fb4088a28f7271d0e49726517b2229"
EXT = "38f6f331db6d201cdbd7c8f9d5b389119052021c22c82a2948e27214cc64e51b"
REF = "d7cc5663ce01a75f883a5f47f9eac3fc9a2be2dda862fe4e8a4366de09f9cd72"
DTS = "150a2581a426ef648e51557808ea2cc3d968abf2624a565a411bab10dc798638"
INIT, TERM, RETRY = "DSIInitSequence", "DSITermSequence", "DSITransferRetryCntr"


def require(ok, msg):
    if not ok:
        raise ValueError(msg)


def digest(b):
    return hashlib.sha256(b).hexdigest()


def pinned(path, expected):
    data = path.read_bytes()
    require(digest(data) == expected, f"Input changed: {path}")
    return data


def acpi_panel(aml):
    # The second 4 KiB ACPI Buffer starts in the middle of '39 B3 40'.
    # Strip AML framing before parsing XML. Do not scrape ASL comments.
    hdr = b"\x11\x86\x00\x01\x0b\x00\x10"
    off = aml.index(hdr + b"<?xml") + len(hdr)
    require(aml[off+4096:off+4096+len(hdr)] == hdr, "PCFG page framing")
    start = off + 4096 + len(hdr)
    return (aml[off:off+4096] + aml[start:start+4096]).rstrip(b'\0 ').decode('ascii')


def fields(text):
    root = ET.fromstring("<Profile>" + re.sub(r"^<\?xml[^>]+\?>", "", text) + "</Profile>")
    result = {}
    for node in root.iter():
        if len(node):
            continue
        require(node.tag not in result, f"Duplicate key {node.tag}")
        result[node.tag] = (node.text or "").strip()
    return result


def seq(value):
    return [bytes.fromhex(line) for line in value.splitlines() if line.strip()]


def dts_packets(dts, name):
    cells = re.search(rf"qcom,mdss-dsi-{name}-command\s*=\s*<([^>]+)>;", dts)[1]
    data = b"".join(int(x, 0).to_bytes(4, "big") for x in cells.split())
    rows = []
    while data:
        typ, last, vc, ack, delay, size = struct.unpack_from(">BBBBBH", data)
        require((last, vc, ack) == (1, 0, 0) and 0 < size <= len(data)-7, "DTS packet")
        rows.append(bytes([typ]) + data[7:7+size])
        if delay:
            rows.append(bytes([255, delay]))
        data = data[7+size:]
    return rows


def tag_info(kmd, tag):
    # Record layout in the exact pinned .401 panel property table.
    name = tag.encode("ascii") + b"\0"
    require(kmd.count(name) == 1, f"Ambiguous or missing driver key {tag}")
    start = kmd.index(name)
    size, kind, addr, limit = struct.unpack_from("<HIQI", kmd, start + 48)
    require(size == len(tag) and addr > 0, f"Tag record mismatch {tag}")
    return kind, limit, addr


def verify(before, after, factory, base, dts, kmd):
    old, new, stock, fw = map(fields, (before, after, factory, base))
    require({k for k in old.keys() | new.keys() if old.get(k) != new.get(k)}
            == {INIT, TERM, RETRY}, "Unexpected profile changes")
    require(new[RETRY] == "2", "Bounded transfer retries required")
    require(fw["DSIControllerMapping"].split() == ["00", "01"] and
            fw["DSILP11AtInit"] == "True" and fw["DisplayResetGpio"] == "98", "PCFG mismatch")
    require(old["DSIRefreshRate"] == stock["DSIRefreshRate"] == "0x780000", "Wrong mode")
    for key, val in (("DSILanes", "3"), ("DSIDSCSliceHeight", "20"),
                     ("DSIDSCSliceWidth", "476"), ("DSIDSCProfileID", "0x8")):
        require(fw[key] == old[key] == stock[key] == val, key)
    require(seq(fw[INIT]) == seq(old[INIT]) == dts_packets(dts, "on"), "Current init mismatch")
    require(seq(fw[TERM]) == dts_packets(dts, "off") == seq("05 28\n05 10"), "Current off mismatch")
    init, term = seq(new[INIT]), seq(new[TERM])
    require(init == seq(stock[INIT]) == [b"\xfd\x03"] + seq(old[INIT])[:-3]
            + seq("FF 78\n05 29\nFF 28"), "Unapproved init payload or timing")
    require(term == seq(stock[TERM]) == seq("05 28\nFF 14\n05 10\nFF 50"), "Wrong power-down")
    require(tag_info(kmd, RETRY)[:2] == (2, 4), "Unsupported retry field")
    require(tag_info(kmd, "DSIPacketTransferHS")[2] - tag_info(kmd, RETRY)[2] == 4,
            "Retry field layout changed")
    # .401 consumes a length DWORD before each packet and a zero DWORD sentinel.
    for tag, packets in ((INIT, init), (TERM, term)):
        kind, limit, _ = tag_info(kmd, tag)
        used = 4 + sum(4 + len(row) for row in packets)
        require(kind == 5 and used <= limit, f"{tag} overflow")
        print(f"{tag}: {len(packets)} records, {used}/{limit} bytes")
    require(len(after.encode("utf-16le")) + 2 <= 4096, "Keep overlay within one page")


def build():
    original = pinned(HERE / "Original.xml", ORIGINAL).decode("ascii")
    stock = pinned(OEM, REF).decode("ascii")
    fw = acpi_panel(pinned(AUX / "live_dsdt.aml", FIRMWARE))
    dts = pinned(AUX / "y700_panel_nt36523.dtsi", DTS).decode("utf8")
    kmd = pinned(GPU / "01-Adreno830/qcdxkm8750.sys", KMD)
    pinned(GPU / "02-Y700PlatformDisplay/qcdxkmext8750_piano.bin", EXT)
    result = [f"<{RETRY}>2</{RETRY}>"]
    for tag in (INIT, TERM):
        result += [f"<{tag}>", *(" " + b.hex(" ").upper() for b in seq(fields(stock)[tag])),
                   f"</{tag}>"]
    left, right = original.index(f"<{INIT}>"), original.index(f"</{INIT}>") + len(INIT) + 3
    candidate = original[:left] + "\n".join(result) + original[right:]
    verify(original, candidate, stock, fw, dts, kmd)
    return original, candidate


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--pack", action="store_true")
    args = ap.parse_args()
    before, after = build()
    print("Candidate SHA256", digest(after.encode()))
    patch = "\n".join(difflib.unified_diff(before.splitlines(), after.splitlines(),
                                           "Original.xml", "Wake-r1.xml", lineterm="")) + "\n"
    print(patch)
    if args.pack:
        script = (HERE / "Panel.ps1").read_text(encoding="ascii").lower()
        for h in [ORIGINAL, digest(after.encode()), FIRMWARE, DP_FIRMWARE, KMD, EXT]:
            require(h in script, "PowerShell pins are out of sync")
    (HERE / "Wake-r1.xml").write_bytes(after.encode("ascii"))
    (HERE / "changes.diff").write_bytes(patch.encode("ascii"))
    if args.pack:
        dest = OUT / "Y700-AuxOS-DSI-Wake-401-r1.zip"
        with zipfile.ZipFile(dest, "w", zipfile.ZIP_DEFLATED) as z:
            for name in ["Original.xml", "Wake-r1.xml", "changes.diff", "Panel.ps1",
                         "README.md", "decode_dsi.py"]:
                z.write(HERE / name, name)
        with zipfile.ZipFile(dest) as z:
            require(z.testzip() is None, "Invalid zip")
        print(dest, digest(dest.read_bytes()))
