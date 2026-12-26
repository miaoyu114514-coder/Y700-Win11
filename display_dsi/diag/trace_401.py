"""Offline only. Extract clock/transfer evidence for one .401 dual-DSI cycle."""
import argparse
from collections import Counter
import csv
from dataclasses import dataclass
import json
from pathlib import Path
import struct
import sys

DISPLAY = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(DISPLAY))
import build
from build import require, digest
from decode_dsi import GUID, records
from r4 import trace_resume as previous

RCG = bytes.fromhex("e4f64fc7ca523a31c4401d23ddeeda4f")
KMS = bytes.fromhex("0550c3f22449b538c624fe493743607b")
HOST = bytes.fromhex("0a2535bc80ba633b593239eca52822e0")
# Byte order on disk, not GUID text. Strict sizes for the Windows .401 WPP sites.
LAYOUT = {
    RCG: {0x11: 4}, KMS: {0x1c: 4, 0x21: 4}, HOST: {0xa: 4, 0xb: 3, 0xd: None, 0xe: None},
    GUID: {0xa: 8, 0xb: 8, 0xc: 3, 0xd: 6, 0xe: 7, 0xf: 4, 0x12: 9, 0x15: 9},
}
BLOCK = 65536
HZ = 19200000
CLOCKS = {1: ("byte0", 0x8180), 2: ("pclk0", 0x8108), 3: ("esc0", 0x81b8),
          4: ("byte1", 0x819c), 5: ("pclk1", 0x8120), 6: ("esc1", 0x81d0)}
DSI = build.OUT / "dsi-work"
ARCHIVE = {
    "r2": (DSI/"r2-10774/Y700R2Dsi10949.etl", "7793410cea0c55c5ab8c0c022ea606b616d5c149c29218a6f0209c3097a545a9"),
    "r3": (DSI/"r3/Y700R3Dsi11301.etl", "e0a32a82f8d81ae8f78d6b1c2aba0a8ff6c0b5e0324d024f5e299270b830fec9"),
    "r4": (DSI/"r4-tree8/private/Y700R4Dsi12551.etl", "f4b790eee5f34b29ed38f8b5161cec8e8298f4c94f6e991c073c94891497e40a"),
}
BOOTS = [build.AUX / f"qcdx_wpp_dp{tag}.etl" for tag in ("", "2", "3")]


@dataclass(frozen=True)
class Event:
    qpc: int
    offset: int
    tid: int
    provider: bytes
    mid: int
    words: tuple


def walk(data):
    """64 KiB, uncompressed logman QPC sessions. Never scan unused buffer tails."""
    require(len(data) >= BLOCK * 2 and not len(data) % BLOCK, "incomplete ETL")
    require(struct.unpack_from("<I", data)[0] == BLOCK and
            struct.unpack_from("<I", data, 376)[0] == 1 and
            struct.unpack_from("<Q", data, 360)[0] == HZ, "unsupported clock/layout")
    for block in range(BLOCK, len(data), BLOCK):
        used, = struct.unpack_from("<I", data, block + 48)
        require(struct.unpack_from("<I", data, block)[0] == BLOCK and
                72 <= used <= BLOCK and used % 8 == 0, "bad ETL block")
        pos, end = block + 72, block + used
        while pos < end:
            require(pos + 40 <= end, "short WPP header")
            n, h, msg, opt, guid, t, tid, _ = struct.unpack_from("<4H16sQII", data, pos)
            require(40 <= n <= end-pos and h == 0x9000 and opt == 0xaa, "unsupported event")
            if msg in LAYOUT.get(guid, {}):
                count = LAYOUT[guid][msg]
                require((n-40) % 4 == 0 and (count is None or n == 40 + count*4), "WPP schema")
                yield Event(t, pos, tid, guid, msg, struct.unpack_from(f"<{(n-40)//4}I", data, pos+40))
            pos += (n + 7) & ~7


def ms(a, b):
    return round((b.qpc - a.qpc) * 1000 / HZ, 4)


def select(rows, g, mid):
    return [x for x in rows if x.provider == g and x.mid == mid]


def single(rows, g, mid):
    result = select(rows, g, mid)
    require(len(result) == 1, f"expected one {g.hex()[:6]}/{mid:02x}, got {len(result)}")
    return result[0]


def clock_group(rows, ref):
    require(Counter(e.words[0] for e in rows) == Counter(CLOCKS.keys()), "incomplete DSI clock samples")
    out = []
    for e in rows:
        ident, initial, later, cfg = e.words
        name, addr = CLOCKS[ident]
        # Per-call original CMD, later CMD, and later CFG. Never a post-lock measurement.
        out.append(dict(clock=name, id=ident, offset=hex(addr), time_ms=ms(ref, e),
                        cmd_in=hex(initial), cmd_at_log=hex(later), cfg_at_log=hex(cfg),
                        src=(cfg >> 8) & 7, update_at_log=later & 1))
    return out


def boot_samples(data):
    events = sorted(walk(data), key=lambda x: (x.qpc, x.offset))
    clocks = select(events, RCG, 0x11)
    require(len(clocks) == 12 and not select(events, GUID, 0xa) and
            not select(events, GUID, 0x15), "expected a boot-only trace")
    return dict(sha256=digest(data), origin="first clock message in this file",
                groups=[clock_group(clocks[i:i+6], clocks[0]) for i in (0, 6)])


def cycle(data):
    events = sorted(walk(data), key=lambda x: (x.qpc, x.offset))
    start = single(events, GUID, 0xa)
    off = single(events, GUID, 0xb)
    stopped = single(events, GUID, 0xc)
    init = single(events, GUID, 0xf)
    timing = single(events, KMS, 0x21)
    sides = select(events, KMS, 0x1c)
    require(off.qpc < stopped.qpc < start.qpc < init.qpc < timing.qpc, "bad power sequence")
    require([e.words[1] for e in sides] == [0, 1], "missing timing setup")
    # Cross-check the old decoder, but use only records located at valid WPP boundaries.
    raw = [e for e in events if e.provider == GUID and e.mid in (0x12, 0x15)]
    decoded = [e for e in records(data) if e["kind"] in ("packet", "read")]
    require({x.offset for x in raw} == {x["offset"] for x in decoded}, "not a framed packet")
    readings = select(events, GUID, 0x15)
    require([e.words[:3] for e in readings] == [(1, 0, 10), (1, 1, 10), (2, 0, 10), (2, 1, 10)],
            "expected paired GET_POWER_MODE on both sides of sleep")
    pre0, pre1, after0, after1 = readings
    require(off.qpc < pre0.qpc < pre1.qpc < stopped.qpc and
            init.qpc < after0.qpc < after1.qpc < sides[0].qpc < sides[1].qpc < timing.qpc,
            "mixed read and timing phases")
    packets = select(events, GUID, 0x12)
    resume = [e for e in packets if start.qpc < e.qpc < init.qpc]
    pp = [e for e in resume if e.words[1] == 0xa and e.words[3] == 128]
    require(len(pp) == 2 and [x.words[0] for x in pp] == [0, 1] and
            pp == resume[-2:], "invalid final PPS pair")
    require(all(e.tid == start.tid for e in [*resume, init, after0, after1, *sides, timing]),
            "mixed wake threads")
    for part in [pre0, pre1, after0, after1]:
        require(part.tid == (off.tid if part.qpc < start.qpc else start.tid), "read thread mismatch")
    clocks = select(events, RCG, 0x11)
    rc_off = [x for x in clocks if stopped.qpc < x.qpc < start.qpc]
    rc_on = [x for x in clocks if start.qpc < x.qpc < resume[0].qpc]
    require(len(clocks) == len(rc_on) + len(rc_off), "unexpected clock phase")
    require(all(x.tid == start.tid for x in rc_on) and all(x.tid == off.tid for x in rc_off),
            "clock thread mismatch")
    setup = previous.report(data)
    require(len(select(events, GUID, 0xd)) == len(select(events, GUID, 0xe)) == 2, "snapshot count")
    for link, s in enumerate(setup["links"]):
        own = [c for c in rc_on if (c.words[0]-1)//3 == link]
        require(own and own[-1].qpc <= s["snapshot_qpc"], "late clock sample")
    def tx(e):
        a = e.words
        return dict(link=a[0], time_ms=ms(start, e), status=a[5], raw_status=a[6],
                    hw=a[7], remaining=a[8])
    def rx(e, anchor):
        a = e.words
        ok = a[3] == a[7] == a[8] == 0 and 0 < a[4] <= 16 and a[5] <= 255
        return dict(link=a[1], time_ms=ms(anchor, e), status=a[3], length_field=a[4],
                    first=hex(a[5]) if ok else None, hw=a[7], rx_status=a[8])
    return dict(
        sha256=digest(data), qpc_hz=HZ, clocks_stop=clock_group(rc_off, off),
        clocks_wake=clock_group(rc_on, start), setup=setup["links"],
        sleep_reads=[rx(e, off) for e in (pre0, pre1)], sleep_gap_ms=ms(pre0, pre1),
        wake_packets=len(resume), wake_tx_errors=sum(any(e.words[5:8]) for e in resume),
        pps=[tx(e) for e in pp], pps_pair_gap_ms=ms(*pp),
        init_return=list(init.words), init_end_ms=ms(start, init),
        wake_reads=[rx(e, start) for e in (after0, after1)],
        init_to_read0_ms=ms(init, after0), read0_to_read1_ms=ms(after0, after1),
        host_write_failure_messages=sum(len(select(events, HOST, i)) for i in (0xd, 0xe)),
        timing_config_ms=[ms(start, e) for e in [*sides, timing]],
        raw_timing_config=[list(e.words) for e in [*sides, timing]],
        raw_irq_samples=None, irq_delivery_count=None, physical_reset_edges=None, rail_measurements=None,
        notes="Completion timestamps only. Configuration logs do not demonstrate scanout, PLL lock or a panel reply.")


def archive():
    return dict(cycles={n: cycle(build.pinned(p, h)) for n, (p, h) in ARCHIVE.items()},
                handoff={p.name: boot_samples(p.read_bytes()) for p in BOOTS})


def export(report, out):
    out.mkdir(parents=True, exist_ok=True)
    with (out / "transfer.csv").open("w", newline="", encoding="utf-8") as stream:
        w = csv.writer(stream)
        w.writerow(["version", "pre_gap_ms", "pps0_ms", "pps1_ms", "pps0_rc", "pps1_rc",
                    "init_end_ms", "get0_ms", "get1_ms", "get0_rc", "get1_rc",
                    "init_to_get0_ms", "get0_to_get1_ms", "timing0_ms", "timing1_ms", "timing_total_ms"])
        for label, x in report["cycles"].items():
            p, r = x["pps"], x["wake_reads"]
            w.writerow([label, x["sleep_gap_ms"], p[0]["time_ms"], p[1]["time_ms"],
                        p[0]["status"], p[1]["status"], x["init_end_ms"], r[0]["time_ms"],
                        r[1]["time_ms"], r[0]["status"], r[1]["status"], x["init_to_read0_ms"],
                        x["read0_to_read1_ms"], *x["timing_config_ms"]])
    with (out / "clock.csv").open("w", newline="", encoding="utf-8") as stream:
        w = csv.writer(stream)
        keys = tuple(report["cycles"]["r4"]["clocks_wake"][0])
        w.writerow(["file", "origin", *keys])
        for label, item in report["cycles"].items():
            for stage in ("stop", "wake"):
                for row in item["clocks_" + stage]:
                    w.writerow([label, stage, *(row[k] for k in keys)])
        for label, item in report["handoff"].items():
            for group in item["groups"]:
                for row in group:
                    w.writerow([label, "first_clock", *(row[k] for k in keys)])
    (out / "comparison.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--etl", type=Path, help="one .401 cycle, no device access")
    mode.add_argument("--archive", type=Path, metavar="LOCAL_OUT_DIR",
                      help="replay archived r2-r4 and earlier handoffs, export CSV and JSON")
    args = parser.parse_args()
    if args.etl:
        print(json.dumps(cycle(args.etl.read_bytes()), indent=2))
    else:
        export(archive(), args.archive)
