"""Read only the archived TB322FU DTB, Android DRM log and local Windows records."""
import argparse
import json
from pathlib import Path
import re
import struct
import sys

DISPLAY = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(DISPLAY))
import build
from build import require, pinned, digest
from r4.platform_401 import audit as platform_audit

ANDROID = DISPLAY.parents[1] / "Y700_MacOS/device_info"
WORK = build.OUT / "dsi-work/wake-analysis"
DTB = "308d899279edec505b0d4298dcfa8c11dfa76e7b937ffc4067775c458b090ae2"
LOG = "4317a5d3f26e8413095f9082f16c12274439d90c6c2ec9dc543bdb5b2f67342c"
BASE = "bdc5d9669f3f76f938f9f64ba40af0a9ae69007b866126bd7534ec247f6943a2"
R4 = "16179e5fe67059f6ab5f85d2c678c636c9f3ea331d5c5feee87373b3f0db5fb8"


def cells(data):
    return [i for i, in struct.iter_unpack(">I", data)]


def strings(data):
    return data.rstrip(b"\0").decode("ascii").split("\0")


def read_tree(blob):
    """FDT v17, with the exact input pinned by android(). No dumper or device access."""
    magic, total, pos, names, _, ver, _, _, nsize, size = struct.unpack_from(">10I", blob)
    end = pos + size
    require(magic == 0xd00dfeed and ver == 17 and
            max(end, names + nsize) <= total <= len(blob), "invalid FDT header")
    tree, stack = {}, []
    while pos + 4 <= end:
        tag, = struct.unpack_from(">I", blob, pos)
        pos += 4
        if tag == 1:
            stop = blob.index(0, pos, end)
            stack.append(blob[pos:stop].decode("ascii"))
            path = "/".join(stack)
            require(path not in tree, "duplicate FDT path")
            tree[path] = {}
            pos = (stop + 4) & ~3
        elif tag == 2:
            require(stack, "FDT depth")
            stack.pop()
        elif tag == 3:
            length, key = struct.unpack_from(">II", blob, pos)
            pos += 8
            require(stack and pos + length <= end and key < nsize, "FDT property bounds")
            key += names
            key = blob[key:blob.index(0, key, names + nsize)].decode("ascii")
            tree["/".join(stack)][key] = blob[pos:pos + length]
            pos = (pos + length + 3) & ~3
        elif tag == 4:
            continue
        elif tag == 9 and not stack:
            return tree
        else:
            raise ValueError(f"unexpected FDT token {tag}")
    raise ValueError("truncated FDT")


def android(folder):
    tree = read_tree(pinned(folder / "live.dtb", DTB))
    ph = {cells(v["phandle"])[0]: k for k, v in tree.items() if "phandle" in v}
    primary = tree["/soc/qcom,dsi-display-primary"]
    default, = cells(primary["qcom,dsi-default-panel"])
    name = ph[default]
    require(name.endswith("/qcom,mdss_dsi_elden_nt36523_csot_3k_dsc_vid"), "wrong primary panel")
    panel = tree[name]
    tlmm, reset, flags = cells(panel["qcom,platform-reset-gpio"])
    # OEM sun-tlmm uses a larger parent window than ACPI GIO0. Resolve by phandle.
    tlmm_node = tree[ph[tlmm]]
    require(strings(tlmm_node["compatible"]) == ["qcom,sun-tlmm"] and "gpio-controller" in tlmm_node
            and reset == 98 and flags == 0, "wrong TLMM or reset")
    te = cells(panel["qcom,platform-te-gpio"])
    require(te == [tlmm, 86, 0], "wrong TE")
    seq = cells(panel["qcom,mdss-dsi-reset-sequence"])
    require(seq == [0, 11, 1, 1, 0, 3, 1, 10], "reset sequence changed")
    bus = "/soc/qcom,qupv3_2_geni_se@8c0000/i2c@888000"
    bias, bl = (tree[bus + "/" + node] for node in ("bias@3e", "bl@76"))

    def pin(owner, state, gpio):
        idx = strings(owner["pinctrl-names"]).index(state)
        groups = [ph[p] for p in cells(owner["pinctrl-" + str(idx)])]
        matches = [tree[g + "/config"] for g in groups if g + "/config" in tree
                   and f"gpio{gpio}" in strings(tree[g + "/config"]["pins"])]
        require(len(matches) == 1, f"{state} GPIO{gpio}")
        cfg = matches[0]
        return dict(state=state, drive_mA=cells(cfg["drive-strength"])[0],
                    settings=sorted(k for k in cfg if k.startswith(("bias-", "input-", "output-"))))

    lines = {}
    for signal, gpio, owner, active, inactive in [
        ("RESET", reset, primary, "panel_active", "panel_suspend"),
        ("VDDIO_EN", 161, primary, "iovdd_enable", "iovdd_disable"),
        ("ENP", 72, bias, "enp_active", "enp_sleep"),
        ("ENN", 73, bias, "enn_active", "enn_sleep"),
        ("BL_EN", 88, bl, "default", "sleep"),
    ]:
        lines[signal] = dict(gpio=gpio, active=pin(owner, active, gpio),
                             inactive=pin(owner, inactive, gpio))
    refs = {key: [ph[i] for i in cells(primary["qcom,dsi-" + key])] for key in ("ctrl", "phy")}
    require(len(refs["ctrl"]) == len(refs["phy"]) == 2, "expected bonded DSI")
    return dict(dtb_sha256=DTB, panel=name, nodes=refs, te_gpio=te[1],
                tlmm_node=ph[tlmm], controller_reg=[hex(n) for n in cells(tlmm_node["reg"])],
                reset_level_ms=list(zip(seq[::2], seq[1::2])),
                lp11_init="qcom,mdss-dsi-lp11-init" in panel,
                pll_names=strings(panel["qcom,dsi-select-clocks"]),
                bias_node=bus + "/bias@3e", backlight_node=bus + "/bl@76", lines=lines)


def android_wakes(folder):
    text = pinned(folder / "dmesg.txt", LOG).decode("utf8", errors="replace")
    # Keep only public board-level timing. Touch bootloader reset is NOT panel reset.
    pats = [
        ("irq0_registration", "dsi-ctrl-0: IRQ 354 registered"),
        ("irq1_registration", "dsi-ctrl-1: IRQ 355 registered"),
        ("bias_enable", "set bias 1"),
        ("touch_fw_reset", "nvt_bootloader_reset 696: end"),
        ("backlight_active", "aw99706a set default pins"),
    ]
    events = []
    for ln, line in enumerate(text.splitlines(), 1):
        for key, needle in pats:
            if needle in line:
                seconds, micros = re.match(r"\[(\d+)\.(\d{6})\]", line).groups()
                us = int(seconds) * 1000000 + int(micros)
                if key == pats[0][0]:
                    events.append([])
                events[-1].append((key, ln, us))
    require(len(events) == 2, "expected two recorded Android wakes")
    out = []
    for rows in events:
        require([x[0] for x in rows] == [x[0] for x in pats], "Android log markers changed")
        out.append({key: dict(line=ln, from_bias_ms=(us-rows[2][2])/1000) for key, ln, us in rows})
    return out


def windows(work):
    live, providers, pep = [(work / (s + ".txt")).read_text(encoding="utf-8-sig")
                             for s in ("live", "providers", "pep-active")]
    boots = [re.search(r"\bBoot=(\d+)", txt)[1] for txt in (live, providers, pep)]
    require(len(set(boots)) == 1, "mixed live snapshots")
    require(build.DP_FIRMWARE in live.lower() and build.EXT in live.lower() and
            R4 in live.lower() and build.KMD in providers.lower() and
            "Base=" + BASE.upper() in pep, "snapshot mismatch")
    pinned(DISPLAY / "r4/Wake-r4.xml", R4)
    base = pinned(build.GPU / "01-Adreno830/qcdxkmbase8750.bin", BASE)
    ext = pinned(build.GPU / "02-Y700PlatformDisplay/qcdxkmext8750_piano.bin", build.EXT)
    require(all(b"GPIO" not in data.upper() for data in (base, ext)), "review GPIO tokens")
    dev = build.OUT / "y700-sm8750-base/Drivers/qcpep.wd8750.inf_arm64_97d9e064106b11d4"
    require(digest((dev / "qcpep8750.sys").read_bytes()) in providers.lower(), "PEP driver mismatch")
    inf = (dev / "qcpep.wd8750.inf").read_bytes()
    candidates = {}
    for key, row in re.findall(r"(?im)^HKR, Resources, (\w+), %REG_BINARY%,[ \t]*(.*)",
                                inf.decode("utf-16" if inf.startswith(b"\xff\xfe") else "latin1")):
        data = bytes(int(x, 16) for x in re.findall(r"0x([0-9a-fA-F]{2})", row))
        candidates[key, len(data), digest(data)] = data
    resources = {}
    for key, length, sha in re.findall(r"(?m)^(\w+) (\d+) ([A-F0-9]{64})$", pep):
        data = candidates[key, int(length), sha.lower()]
        require(data.startswith(b"AeoB") and b"GPIO" not in data.upper()
                and b"GPU0" not in data.upper(), f"inspect {key} before use")
        resources[key] = dict(length=len(data), sha256=sha)
    require(set(resources) == set("VRDL NSTC DSGP DMPP GBDL CCGP HLCB SRDL".split()), "PEP resources")
    plat = platform_audit()
    for key in ("reset", "panel_power"):
        states = plat["platform"][key]
        require(states and not any(states.values()), f"{key} has actions")
    return dict(boot=boots[0], display_resources=plat["display_resources"],
                platform=plat["platform"], base_sha256=BASE, ext_sha256=build.EXT,
                kmd_sha256=build.KMD, active_pep=resources, gpio_ascii_tokens_found=False,
                scope="Only the examined tables. Does not rule out code paths or retained firmware state.")


def report(folder=ANDROID, work=WORK):
    return dict(android=android(folder), android_log_sha256=LOG, android_wakes=android_wakes(folder),
                windows=windows(work), physical_waveforms=None, measured_voltages=None)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--android-dir", type=Path, default=ANDROID)
    parser.add_argument("--work", type=Path, default=WORK)
    args = parser.parse_args()
    print(json.dumps(report(args.android_dir, args.work), indent=2))
