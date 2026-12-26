"""Decode cached PanelSense output locally. Never starts a driver or requests a new observation."""
import argparse
import base64
import csv
import datetime
import hashlib
import json
from pathlib import Path
import re
import struct

PINS = {98: "RESET_N", 161: "VDDIO_EN", 72: "ENP", 73: "ENN", 88: "BL_EN"}
SIZE = 216


def check(ok, why):
    if not ok:
        raise ValueError(why)


def extract(text):
    lines = re.findall(r"(?m)^Report=(\S+)\r?$", text)
    check(len(lines) == 1, "expected one observation")
    return base64.b64decode(lines[0], validate=True)


def decode(buf):
    check(len(buf) == SIZE, "invalid length")
    version, size, ticket, hz, *tail = struct.unpack_from("<IIqq6I", buf)
    check((version, size, hz) == (0x31535059, SIZE, 19200000), "unknown format or QPC")
    check(tail == [*PINS, 3], "unknown pins/count")
    check(0 < ticket < 2650467744000000000, "invalid FILETIME")
    armed = datetime.datetime(1601, 1, 1, tzinfo=datetime.timezone.utc)
    armed += datetime.timedelta(microseconds=ticket // 10)
    frames = []
    first, = struct.unpack_from("<q", buf, 48)
    last = 0
    for i in range(3):
        start, *words, end = struct.unpack_from("<q10Iq", buf, 48 + 56*i)
        check(0 < start <= end and start > last and end-first <= hz*15, "invalid QPC sequence")
        check(0xffffffff not in words, "invalid GPIO read")
        rows = []
        for pin, cfg, io in zip(PINS, words[::2], words[1::2]):
            func, oe = (cfg >> 2) & 15, (cfg >> 9) & 1
            sense, latch = io & 1, (io >> 1) & 1
            state = "unconfirmed"
            if func == 0 and oe and sense == latch:
                state = "high" if latch else "low"
            rows.append(dict(pin=pin, name=PINS[pin], cfg=hex(cfg), in_out=hex(io),
                             mux=func, oe=oe, pull_code=cfg & 3, drive_code=(cfg >> 6) & 7,
                             input_bit=sense, output_latch=latch, state=state))
        frames.append(dict(index=i, start_qpc=start, end_qpc=end, ms=round((start-first)*1000/hz, 6),
                           span_us=round((end-start)*1000000/hz, 4), pins=rows))
        last = end
    return dict(armed_utc=armed.isoformat(), qpc_hz=hz, sha256=hashlib.sha256(buf).hexdigest(),
                unchanged_at_samples=all(f["pins"] == frames[0]["pins"] for f in frames),
                all_high_at_samples=all(p["state"] == "high" for f in frames for p in f["pins"]),
                frames=frames, measured_voltages=None, reset_pulse=None,
                scope="Three separated screen-on observations. No data between observations or across suspend.")


def verify_text(baseline, status):
    raw = extract(baseline)
    check(raw == extract(status), "cached report mismatch")
    a = re.findall(r"(?m)^Action=Baseline Boot=(\d+)", baseline)
    b = re.findall(r"(?m)^Action=Status Boot=(\d+)", status)
    check(len(a) == 1 and a == b, "different boot sessions")
    check(f"Verified=1 Stopped=1 Start=3 Armed=False Boot={a[0]}" in baseline, "incomplete verification")
    check("Stopped=1 Start=3" in status and "Armed=False" in status, "check final service state")
    before, after = [json.loads(re.search(r"(?m)^" + key + r"=(\{.*\})", baseline)[1])
                     for key in ("Before", "After")]
    for lamp in (before, after):
        check(lamp["Version"] == 1 and lamp["On"] == 1 and
              not (lamp["Blank"] or lamp["SystemBlank"] or lamp["Result"]) and
              lamp["Level"] > 0 and lamp["Percent"] > 0, "invalid screen-on baseline")
    check(all(before[key] == after[key] for key in ("OffCount", "OnCount")), "display transition")
    return dict(boot=int(a[0]), before=before, after=after, **decode(raw))


def recorded(folder):
    return verify_text(*[(folder / f"probe-{k}.txt").read_text(encoding="utf-8-sig")
                         for k in ("baseline", "status")])


def export(folder):
    report = recorded(folder)
    (folder / "gpio-screen-on.json").write_text(json.dumps(report, indent=2)+"\n", encoding="utf-8")
    with (folder / "gpio-screen-on.csv").open("w", encoding="utf-8", newline="") as stream:
        keys = ["index", "ms", "span_us"]
        fields = [*keys, *report["frames"][0]["pins"][0]]
        writer = csv.DictWriter(stream, fieldnames=fields)
        writer.writeheader()
        for frame in report["frames"]:
            for row in frame["pins"]:
                writer.writerow({**{k: frame[k] for k in keys}, **row})
    return report


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path, help="directory with probe-baseline.txt and probe-status.txt")
    args = parser.parse_args()
    result = export(args.folder)
    print("Boot", result["boot"], "unchanged", result["unchanged_at_samples"],
          "all high", result["all_high_at_samples"], "report sha256", result["sha256"])
