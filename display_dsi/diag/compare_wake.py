"""Reconcile a paired screen-on and post-wake .401 capture offline, within one boot."""
import argparse
import csv
from datetime import datetime
import json
from pathlib import Path
import re

from board import WORK
from build import require, digest
from sense import decode
import trace_401 as tr


def line(source, pattern):
    matches = re.findall(pattern, source, re.MULTILINE)
    require(len(matches) == 1, "missing or ambiguous " + pattern)
    return matches[0]


def paired(baseline, raw, stop, etl):
    gpio = decode.decode(decode.extract(raw))
    boot = baseline["boot"]
    require(f"BootID={boot} Stopped=1 Armed=False Original={baseline['sha256'].upper()}" in raw,
            "wrong baseline or boot")
    require(line(stop, r"^Time=\S+ Boot=(\d+) ") == str(boot), "different ETL boot")
    require(f"Verified=1 Stopped=1 Start=3 Armed=False Boot={boot}" in raw and
            "Status=Stopped\nArmed=False" in stop, "sampling state not closed")
    require(line(stop, r"^ScreenOnBaseline=(\w+)$").lower() == baseline["sha256"] and
            line(stop, r"^Report=(\w+)$").lower() == gpio["sha256"] and
            gpio["sha256"] != baseline["sha256"], "stale or corrupt GPIO report")
    require("TraceActive=False" in stop and line(stop, r"^Buffers Lost: +(\d+)$") == "0",
            "trace incomplete or missing buffers")
    size, sha = line(stop, r"^ETL=(\d+) SHA256=([0-9A-F]+)$")
    require(len(etl) == int(size) and digest(etl) == sha.lower(), "ETL integrity failure")
    sid, stime, wid, wtime = line(raw, r"^Sleep=(\d+) (\S+) Wake=(\d+) (\S+)$")
    require(int(sid) > boot and int(wid) > int(sid) and line(stop, r"^Attempt=(\d+)$") == wid,
            "sleep/wake record mismatch")
    duration = (datetime.fromisoformat(wtime) - datetime.fromisoformat(stime)).total_seconds()
    require(duration > 0, "invalid sleep duration")
    before, after = (json.loads(line(raw, "^" + k + r"=(\{.*\})$")) for k in ("Before", "After"))
    for lamp in (before, after):
        require(lamp["On"] and not any(lamp[k] for k in ("SystemBlank", "Blank", "Result"))
                and lamp["Level"] > 0 and lamp["Percent"] > 0, "display has not resumed")
        require(all(lamp[k] == baseline["after"][k]+1 for k in ("OffCount", "OnCount")),
                "expected exactly one display cycle")
    data = tr.cycle(etl)
    ev = sorted(tr.walk(etl), key=lambda e: (e.qpc, e.offset))
    pre, _, _, last = tr.select(ev, tr.GUID, 0x15)
    require(baseline["qpc_hz"] == gpio["qpc_hz"] == data["qpc_hz"] and
            baseline["frames"][-1]["end_qpc"] < pre.qpc < last.qpc < gpio["frames"][0]["start_qpc"],
            "inconsistent QPC order")
    lag = (gpio["frames"][0]["start_qpc"] - last.qpc) / gpio["qpc_hz"]
    require(baseline["unchanged_at_samples"], "unstable reference")
    original = baseline["frames"][0]["pins"]
    identical = all(f["pins"] == original for f in gpio["frames"])
    return dict(boot=boot, sleep_record=int(sid), wake_record=int(wid),
                sleep_time=stime, wake_time=wtime, sleep_seconds=duration,
                read1_completion_to_gpio_seconds=round(lag, 6),
                before=before, after=after, baseline_sha256=baseline["sha256"], baseline_pins=original,
                post_wake=gpio, all_sampled_pin_words_match=identical, display=data,
                limit="Discrete GPIO observations after recovery of the OS only. No edge, rail or raw IRQ capture.")


def read(path):
    return path.read_text(encoding="utf-8-sig")


def run(folder):
    base = decode.recorded(folder.parent)
    files = list((folder/"private").glob("Y700PanelWake*.etl"))
    require(len(files) == 1, "one ETL expected")
    etl = files[0].read_bytes()
    data = paired(base, read(folder/"after-wake-raw.txt"), read(folder/"trace-stop.txt"), etl)
    history = tr.archive()
    previous = history["cycles"]["r4"]
    this = data["display"]
    current = f"r4-{data['boot']}"
    history["cycles"][current] = this
    def compare(rows):
        return [(c["clock"], c["cmd_in"], c["cmd_at_log"], c["cfg_at_log"]) for c in rows]
    def packets(buf):
        return [e.words for e in sorted(tr.walk(buf), key=lambda e: e.qpc)
                if e.provider == tr.GUID and e.mid == 0x12]
    data["r4_comparison"] = dict(
        matching_clock_samples=all(compare(this[k]) == compare(previous[k])
                                   for k in ("clocks_stop", "clocks_wake")),
        matching_snapshots=[a["snapshot"] == b["snapshot"] for a,b in zip(this["setup"], previous["setup"])],
        matching_packet_log_fields=packets(etl) == packets(tr.ARCHIVE["r4"][0].read_bytes()),
        matching_timing_config=this["raw_timing_config"] == previous["raw_timing_config"])
    tr.export(history, folder)
    (folder/"paired.json").write_text(json.dumps(data, indent=2)+"\n", encoding="utf-8")
    with (folder/"gpio-pair.csv").open("w", newline="", encoding="utf-8") as out:
        keys = ["phase", "index", "sample_begin_qpc", "ms_since_first_in_phase", "read_span_us",
                *data["baseline_pins"][0]]
        writer = csv.DictWriter(out, fieldnames=keys)
        writer.writeheader()
        for stage, series in [("screen_on", base), ("post_wake_black", data["post_wake"])]:
            for frame in series["frames"]:
                for p in frame["pins"]:
                    writer.writerow(dict(phase=stage, index=frame["index"], sample_begin_qpc=frame["start_qpc"],
                                         ms_since_first_in_phase=frame["ms"], read_span_us=frame["span_us"], **p))
    return data


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path, nargs="?", default=WORK / "wake-12734")
    out = run(parser.parse_args().folder)
    print(json.dumps({k:out[k] for k in ("boot","sleep_seconds","read1_completion_to_gpio_seconds",
                                          "all_sampled_pin_words_match","r4_comparison")}, indent=2))
