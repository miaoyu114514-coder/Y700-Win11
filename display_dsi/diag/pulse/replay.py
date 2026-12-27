"""Offline pairing of a PanelPulse trace and the same boot's uncompressed .401 ETL."""
import argparse
from bisect import bisect_right
import csv
from datetime import datetime
import json
from pathlib import Path
import re
import statistics
import struct
import sys

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
import trace_401 as tr
from build import require, digest, pinned
from board import WORK
from sense.decode import PINS, recorded

HZ = 19_200_000
HEAD = struct.Struct("<IIqqq6I8B")
EDGE = struct.Struct("<11I")
STAMP = struct.Struct("<II")
DATA = HEAD.size + 512 * EDGE.size
OUT = HERE.parents[2] / "out/dsi-work/pulse-12946"
VERSION = 0x31504c59


def pin(gpio, cfg, io):
    ie, latch = io & 1, (io >> 1) & 1
    oe, mux = (cfg >> 9) & 1, (cfg >> 2) & 15
    level = "unknown"
    if mux == 0 and oe and ie == latch:
        level = "high" if ie else "low"
    return dict(gpio=gpio, name=PINS[gpio], cfg=hex(cfg), in_out=hex(io),
                input=ie, latch=latch, oe=oe, mux=mux, level=level)


def parse(data):
    require(len(data) >= DATA + STAMP.size, "short Pulse log")
    magic, mode, ticket, hz, first, count, changes, reason, ms, target, capacity, *pins = HEAD.unpack_from(data)
    require(magic == VERSION and hz == HZ and first > 0 and ticket > 0, "header or QPC mismatch")
    require(pins == [*PINS, 0, 0, 0] and target == 1000 and capacity == 512, "layout mismatch")
    require((mode, ms) in ((1, 2000), (2, 240000)) and reason in (1, 2), "incomplete or saturated")
    require(0 < count <= (4096 if mode == 1 else 262144) and 1 <= changes <= min(512, count), "counts")
    require(len(data) == DATA + count * STAMP.size, "invalid sample length")
    edges = []
    for i in range(changes):
        pos, *w = EDGE.unpack_from(data, HEAD.size+i*EDGE.size)
        require((pos == 0 if i == 0 else edges[-1]["index"] < pos < count) and
                0xffffffff not in w, "bad edge index or invalid register")
        vector = [pin(n, a, b) for n, a, b in zip(PINS, w[::2], w[1::2])]
        require(not edges or vector != edges[-1]["pins"], "duplicate change")
        edges.append(dict(index=pos, pins=vector))
    require(not any(data[HEAD.size+changes*EDGE.size:DATA]), "uninitialized edge area")
    ticks, widths, index = [], [], []
    q, k = first, 0
    for i, (delta, span) in enumerate(STAMP.iter_unpack(data[DATA:])):
        require((delta == 0 if i == 0 else delta > 0 and delta >= widths[-1]), "overlap or invalid delta")
        q += delta
        require(q-first < ms*(HZ//1000), "samples outside recording limit")
        if k+1 < changes and i == edges[k+1]["index"]:
            k += 1
        ticks.append(q)
        widths.append(span)
        index.append(k)
    require(k+1 == changes, "unseen change")
    for e in edges:
        j = e["index"]
        e["first_qpc"] = ticks[j]
        e["from_ms"] = round((ticks[j]-first)*1000/HZ, 6)
    return dict(mode=mode, ticket=ticket, hz=hz, count=count, changes=changes, reason=reason,
                first=first, last=q, duration_ms=round((q-first)*1000/HZ,6), sha256=digest(data),
                ticks=ticks, widths=widths, index=index, edges=edges)


def rel(a, b):
    return round((b-a)*1000/HZ, 6)


def window(pulse, anchor, lo, hi):
    """Conservative time bound including the full uncertainty in register read time.

    A sample is only used if its whole [start,end] is inside this window.
    The longest hypothetical low pulse between two high observations is bounded
    by next_end - previous_start. Include leading and trailing margins too.
    """
    require(hi > lo, "reversed interval")
    t, w = pulse["ticks"], pulse["widths"]
    first = bisect_right(t, lo-1)
    stop = bisect_right(t, hi)
    selected = [i for i in range(first,stop) if t[i]+w[i] <= hi]
    info = dict(start_ms=rel(anchor,lo), end_ms=rel(anchor,hi), count=len(selected))
    if not selected:
        return dict(info, worst_bound_ms=rel(lo,hi), levels=None, excludes_11ms_low=False, excludes_3ms_low=False)
    begin, end = selected[0], selected[-1]
    bounds = [(lo,t[begin]+w[begin]), (t[end],hi)]
    bounds.extend((t[i],t[j]+w[j]) for i,j in zip(selected,selected[1:]))
    a,b=max(bounds,key=lambda ab:ab[1]-ab[0])
    states={pulse["index"][i] for i in selected}
    levels={str(n):sorted({pulse["edges"][s]["pins"][j]["level"] for s in states})
            for j,n in enumerate(PINS)}
    def excludes(duration_ms):
        # A shorter interval cannot test a longer pulse.
        if hi-lo < duration_ms*(HZ//1000):
            return None
        return levels["98"]==["high"] and (b-a)*1000 < HZ*duration_ms
    return dict(info, levels=levels, worst_bound_ms=rel(a,b), gap_start_ms=rel(anchor,a),
                gap_end_ms=rel(anchor,b), first_sample=begin, last_sample=end,
                excludes_11ms_low=excludes(11), excludes_3ms_low=excludes(3))


def sample_stats(p):
    t, w = p["ticks"], p["widths"]
    require(len(t) > 2, "insufficient samples")
    intervals = [(j-i)*1000/HZ for i,j in zip(t,t[1:])]
    return dict(median_ms=round(statistics.median(intervals),6),
                p99_ms=round(statistics.quantiles(intervals,n=100)[98],6),
                max_span_us=round(max(w)*1_000_000/HZ, 4),
                full=window(p,t[0],t[0],t[-1]+w[-1]))


def short(p):
    return {k:v for k,v in p.items() if k not in ("ticks","index","widths")}


def one(text, pattern):
    hits = re.findall(pattern,text,re.M)
    require(len(hits)==1, "expected one "+pattern)
    return hits[0]


def load(folder):
    def log(stem):
        return (folder/(stem+".txt")).read_text(encoding="utf-8-sig")
    start, stop, arm, disarm, check, health = map(log, ("trace-start","trace-stop","pulse-start",
                                                       "pulse-stop","selftest","wake-health"))
    boots = {one(x, r"^Time=\S+ Boot=(\d+) ") for x in (start,stop,arm,disarm,check,health)}
    require(len(boots)==1, "mixed boots")
    boot = int(boots.pop())
    require("TraceActive=False" in stop and one(stop,r"^Buffers Lost: +(\d+)$")=="0", "trace lost")
    require("Y700PanelPulse State=Stopped Start=3" in disarm and "Wake Arm=False" in disarm and
            "Armed=False Done=0" in stop and "SelfTest Arm=False" in check, "capture still active")
    etl_n, etl_h = one(stop, r"^ETL=(\d+) SHA256=([A-F0-9]{64})$")
    data = pinned(folder/f"private/Y700PulseDSI{boot}.etl",etl_h.lower())
    require(len(data) == int(etl_n), "ETL length")
    def log_data(phase, text, mode):
        n, states, reason, size, h = one(text, rf"^Report={phase} Count=(\d+) States=(\d+) Stop=(\d+) Bytes=(\d+) SHA=([A-F0-9]{{64}})$")
        b = pinned(folder/f"private/{phase}.bin",h.lower())
        p = parse(b)
        require((mode,len(b),p["count"],p["changes"],p["reason"]) ==
                (p["mode"],int(size),int(n),int(states),int(reason)), "report metadata")
        require(str(p["ticket"]) == one(text, rf"^{phase} Arm=False Ready=(\d+) Done=0 "), "wrong recording")
        return p
    test, pulse = log_data("SelfTest",check,1), log_data("Wake",disarm,2)
    require(test["last"] < pulse["first"] and test["sha256"].upper() in arm and
            str(pulse["ticket"])==one(arm,r"^WakeReady=(\d+) "), "capture pairing")
    sleep, wake = [one(health,rf"^(\d+) (\S+) Microsoft-Windows-Kernel-Power {i} LV=") for i in (506,507)]
    require(int(one(start,r"^Marker=(\d+) "))<int(sleep[0])<int(wake[0]),"unrelated power events")
    duration=(datetime.fromisoformat(wake[1])-datetime.fromisoformat(sleep[1])).total_seconds()
    before,after = [json.loads(one(text, "^"+key+r"=(\{.*\})$")) for text,key in
                    [(arm,"Before"),(disarm,"LampAfter")]]
    require(duration>0 and all(after[k]==before[k]+1 for k in ("OffCount","OnCount")),"display cycle")
    return data,test,pulse,dict(boot=boot, start=list(sleep), end=list(wake), seconds=duration,
                                backlight_before=before,backlight_after=after)


def pair(data, pulse):
    r = tr.cycle(data)
    events=sorted(tr.walk(data),key=lambda e:(e.qpc,e.offset))
    single = lambda mid: tr.single(events,tr.GUID,mid)
    begin, off, init = (single(i) for i in (10,11,15))
    reads = tr.select(events,tr.GUID,21)
    writes = [e for e in tr.select(events,tr.GUID,18) if begin.qpc<e.qpc<init.qpc]
    anchor=begin.qpc
    require(pulse["mode"]==2 and pulse["hz"]==r["qpc_hz"] and
            pulse["first"]<off.qpc<anchor<reads[-1].qpc<pulse["last"], "GPIO log missing full cycle")
    tick=HZ//1000
    windows={
        "off":(off.qpc-100*tick,off.qpc+350*tick),
        "sleep_including_wake":(off.qpc,anchor+700*tick),
        "wide":(anchor-5000*tick,anchor+5000*tick),
        "wake":(anchor-500*tick,anchor+700*tick),
        "before_first_write":(anchor-100*tick,writes[0].qpc),
        "begin_to_first_write":(anchor,writes[0].qpc),
        "first_snapshot_to_first_write":(r["setup"][0]["snapshot_qpc"],writes[0].qpc),
        "after_setup_before_first_write":(r["setup"][-1]["snapshot_qpc"],writes[0].qpc),
        "init_to_first_read_result":(init.qpc,reads[2].qpc),
        "between_read_results":(reads[2].qpc,reads[3].qpc),
    }
    win={k:window(pulse,anchor,a,b) for k,(a,b) in windows.items()}
    points=[]
    def add(label,e,link=None):
        points.append(dict(event=label,link=link,qpc=e.qpc,ms=rel(anchor,e.qpc)))
    add("stop_begin",off)
    add("stop_end",single(12))
    add("resume_begin",begin)
    for q in tr.select(events,tr.GUID,14):
        add("setup_snapshot",q,q.words[0])
    for q in reads:
        add("GET_POWER_MODE_result",q,q.words[1])
    for link in (0,1):
        add("first_write",next(q for q in writes if q.words[0]==link),link)
    for q in tr.select(events,tr.GUID,18):
        link,typ,cmd,n=q.words[:4]
        if typ==5 and n==1 and cmd in (0x10,0x11,0x28,0x29):
            add("DCS_"+hex(cmd),q,link)
        elif typ==0x0a and n==128:
            add("DSC_PPS",q,link)
    add("init_end",init)
    points.sort(key=lambda x:x["qpc"])
    # Packet type 0x0a denotes PPS here. A GET_POWER_MODE result has a
    # different WPP message id (0x15) and command byte 0x0a.
    r["logged_dcs_soft_reset_links"] = [e.words[0] for e in writes
        if e.words[1] in (0x05,0x15,0x39) and e.words[2] == 1]
    r["wake_packets_per_link"] = [sum(e.words[0] == link for e in writes) for link in (0,1)]
    gaps = [(pulse["ticks"][i-1], t+pulse["widths"][i]) for i,t in enumerate(pulse["ticks"]) if
            i and t+pulse["widths"][i]-pulse["ticks"][i-1]>=3*tick]
    return dict(dsi=r,windows=win,anchor=anchor,markers=points,
                gaps_ge3ms=[dict(start_ms=rel(anchor,a),end_ms=rel(anchor,b),bound_ms=rel(a,b)) for a,b in gaps],
                irq_samples=None, analog_voltage=None,
                limit="Only GPIO readback and WPP markers. The observer can affect residency. No DSI MMIO reads.")


def csv_rows(path, rows, fields=None):
    with path.open("w", encoding="utf8", newline="") as f:
        w=csv.DictWriter(f,fieldnames=fields or list(rows[0]))
        w.writeheader()
        w.writerows(rows)


def run(folder=OUT):
    data,test,pulse,os_events=load(folder)
    result=pair(data,pulse)
    anchor=result["anchor"]
    previous=recorded(WORK)
    ref=[(p["pin"],p["cfg"],p["in_out"]) for p in previous["frames"][0]["pins"]]
    def matches(stream):
        return all([(p["gpio"],p["cfg"],p["in_out"]) for p in e["pins"]]==ref for e in stream["edges"])
    def records_etl(buf):
        return [e.words for e in sorted(tr.walk(buf),key=lambda e:(e.qpc,e.offset))
                if e.provider == tr.GUID and e.mid == 0x12]
    ref_packets = records_etl(data)
    prior = {"r4-12551":tr.ARCHIVE["r4"],
             "r4-12734":(WORK/"wake-12734/private/Y700PanelWake12734.etl",
               "a33d2227f825de3e5dfb5b1d6a2e39d389ab62a1556ed16fc0067a20c7ecdeab")}
    def summary(s,same):
        return dict(logged_write_fields_match=same,
            read_before=[x["first"] for x in s["sleep_reads"]],
            read_after_rc=[x["status"] for x in s["wake_reads"]],
            pps_rc=[x["raw_status"] for x in s["pps"]],
            init_end_ms=s["init_end_ms"],to_read0_ms=s["init_to_read0_ms"],
            read0_to_read1_ms=s["read0_to_read1_ms"])
    compare={}
    for label,(p,sha) in prior.items():
        prior_data=pinned(p,sha)
        compare[label]=summary(tr.cycle(prior_data),records_etl(prior_data)==ref_packets)
    compare["r4-"+str(os_events["boot"])]=summary(result["dsi"],True)
    result.update(r4_runs=compare, os=os_events, test=short(test), pulse=short(pulse),
                  test_stats=sample_stats(test), capture_stats=sample_stats(pulse),
                  matches_screen_on_reference=matches(pulse), selftest_matching=matches(test))
    csv_rows(folder/"windows.csv", [dict(window=k,**{a:b for a,b in win.items() if a!="levels"})
                                       for k,win in result["windows"].items()])
    csv_rows(folder/"markers.csv",result["markers"])
    csv_rows(folder/"gaps.csv",result["gaps_ge3ms"],["start_ms","end_ms","bound_ms"])
    with (folder/"samples.csv").open("w",encoding="utf8",newline="") as file:
        out=csv.writer(file)
        out.writerow(["sample","qpc","relative_ms","span_us","prior_gap_bound_ms","state",*PINS.values()])
        for i,(t,w,k) in enumerate(zip(pulse["ticks"],pulse["widths"],pulse["index"])):
            out.writerow([i,t,rel(anchor,t),round(w*1e6/HZ,4),rel(pulse["ticks"][i-1],t+w) if i else 0,
                          k,*[p["level"] for p in pulse["edges"][k]["pins"]]])
    (folder/"result.json").write_text(json.dumps(result,indent=2)+"\n",encoding="utf8")
    return result


if __name__=="__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder",nargs="?",type=Path,default=OUT)
    x=run(parser.parse_args().folder)
    print("boot", x["os"]["boot"],"samples",x["pulse"]["count"],"states",x["pulse"]["changes"])
    print("same as screen-on reference",x["matches_screen_on_reference"])
    for name, v in x["windows"].items():
        print(name, v["count"],v["worst_bound_ms"],"excludes_11ms_low",v["excludes_11ms_low"])
