"""Offline .401 QCDX WPP reader for the specific uncompressed QPC traces of this project."""
import argparse
import json
from pathlib import Path
import struct

# WPP message GUID, not a provider control GUID. Matches .401 on the Y700.
GUID = bytes.fromhex("ee1f6bde55ad9b3cdb9023f058047733")
WORDS = {0x12: 9, 0x15: 9, 0x1A: 4, 0x1C: 4, 0x24: 9}
DCS = {0x28: 'display-off', 0x10: 'sleep-in', 0x11: 'sleep-out', 0x29: 'display-on'}


def records(data):
    pos = 0
    while True:
        i = data.find(GUID, pos)
        if i < 0:
            return
        pos = i + len(GUID)
        if i < 8:
            continue
        size, header, msg, options = struct.unpack_from("<4H", data, i - 8)
        count = WORDS.get(msg)
        if (header != 0x9000 or options != 0xaa or not count or
                size != 40 + 4*count or i - 8 + size > len(data)):
            continue
        ticks, tid, pid = struct.unpack_from("<QII", data, i+16)
        values = struct.unpack_from(f"<{count}I", data, i+32)
        row = dict(qpc=ticks, offset=i-8, msg=hex(msg), tid=tid, pid=pid, raw=values)
        if msg == 0x24:
            row.update(kind="mode", width=values[2], height=values[3], hz=values[4],
                       pixel_rate=values[5], vtotal=values[7], htotal=values[8])
        elif msg == 0x15:
            # .401 readback event. On failure the in/out length may still
            # contain capacity (16), and the zero-initialized buffer is invalid.
            phase, link, cmd, status, count, first, second, hw, rx = values
            if link > 1 or cmd > 255 or phase not in (1, 2, 3):
                continue
            valid = (status == hw == rx == 0 and 1 <= count <= 16 and first <= 255)
            row.update(kind="read", phase=phase, link=link, cmd=hex(cmd),
                       status=status, length_field=count, hw=hw, rx_status=rx,
                       first=hex(first) if valid else None,
                       second=hex(second) if valid and count > 1 and second <= 255 else None)
        elif msg == 0x12:
            link, dtype, cmd, length, hs, status, raw, hw, remaining = values
            if link > 1 or dtype > 255 or hs > 1:
                continue
            row.update(kind="packet", link=link, dtype=hex(dtype), cmd=hex(cmd) if length else None,
                       length=length, hs=hs, status=status, transfer_status=raw,
                       hw=hw, counter=remaining)
            if dtype == 0x05 and length == 1 and cmd in DCS:
                row["dcs"] = DCS[cmd]
        else:
            row.update(kind="sequence" if msg == 0x1A else "sequence-per-link",
                       selector=values[0], flags=values[1], status=values[2], hw=values[3])
        yield row


def analyze(data):
    events = sorted(records(data), key=lambda e: (e["qpc"], e["offset"]))
    cmds = [e for e in events if "dcs" in e]
    signals = [e for e in events if e.get("status") or e.get("hw")
               or e.get("transfer_status") or e.get("rx_status")]
    reads = [e for e in events if e["kind"] == "read" and e["cmd"] == "0xa"]
    modes = sorted({(e['width'], e['height'], e['hz']) for e in events if e["kind"] == "mode"})
    # Do not deduce panel success, retry count or a physical PLL state from these messages.
    return dict(modes=modes, packets=sum(e['kind'] == 'packet' for e in events),
                tx_errors=sum(e["kind"] == "packet" for e in signals),
                power_reads=[{k:e[k] for k in ("qpc","phase","link","status","first")} for e in reads],
                invalid_power_reads=sum(e["first"] is None for e in reads),
                nonzero_records=len(signals), dcs=[(e["qpc"], e["link"], e["dcs"]) for e in cmds],
                events=events, warning=("Power-mode readback failed. A successful write does not establish panel state."
                                        if any(e["first"] is None for e in reads)
                                        else "No DCS power packets captured; resume unverified." if not cmds
                                        else "Packet trace only. Confirm both halves of the panel visually."))


if __name__ == "__main__":
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("etl", type=Path)
    ap.add_argument("--json", action="store_true")
    args = ap.parse_args()
    result = analyze(args.etl.read_bytes())
    if not args.json:
        events = result.pop("events")
        result['matching_events'] = len(events)
    print(json.dumps(result, indent=2))
