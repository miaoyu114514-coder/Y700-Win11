"""Offline only. Decode this Y700's GPU0 resources, not the current state of a rail."""
from pathlib import Path
import struct
import re
import json
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import build as base
from build import require as check


def record(blob, start, end):
    """Only the simple G0MD records in the pinned Piano extension."""
    check(start+4 <= end <= len(blob), "short TLV")
    kind, size = struct.unpack_from('<HH', blob, start)
    pos = start+4
    stop = pos+size
    check(stop <= end, "TLV boundary")
    if kind == 0 and size == 8:
        return stop, struct.unpack_from('<Q', blob, pos)[0]
    if kind == 1 and size and blob[stop-1] == 0:
        return stop, blob[pos:stop-1].decode('ascii')
    check(kind == 3, "unknown TLV")
    children = []
    while pos < stop:
        pos, child = record(blob, pos, stop)
        children.append(child)
    return stop, children


def power(blob):
    tag, off, size = struct.unpack_from('<4sII', blob, 0x4c)
    check(tag == b'G0MD' and struct.unpack_from('<4sII', blob, off) == (b'AeoB', size, 1), "GPU extension")
    end, gpu = record(blob, off+12, off+size)
    check(end == off+size and gpu[:3] == ['DEVICE', 130, r'\_SB.GPU0'], "wrong component")
    comp = gpu[3]
    check(comp[:2] == ['COMPONENT', 0], "display component")
    sets = {s[1]:s for s in comp[2:] if s[0]=='PSTATE_SET'}
    states = {}
    for num, name in [(0, 'INTERNAL1_RESET'), (2, 'INTERNAL1_SCAN_CONTROL'), (7, 'INTERNAL1_PANEL_POWER')]:
        pos = blob.index(name.encode()+b'\0')
        check(blob[pos-27:pos-16] == b'PSTATE_SET\0' and
              struct.unpack_from('<Q',blob,pos-12)[0] == num, name)
        states[name] = {s[1]:s[2:] for s in sets[num][3:] if s[0]=='PSTATE'}
    clocks = {}
    for mode, actions in states['INTERNAL1_SCAN_CONTROL'].items():
        clocks[mode] = [arg for typ,arg in actions if typ=='CLOCK' and
                        re.search(r'mdss_(byte|esc|pclk)[01]_',arg[0])]
    check(len(clocks[0])==8 and clocks[1]==[[clk,2] for clk,v in reversed(clocks[0])] and
          all(v==1 for clk,v in clocks[0]), "clock tables")
    check([re.search(r'[01]',clk)[0] for clk,v in clocks[0]] == list('00001111'), "clock order")
    f1 = next(s for s in comp[2:] if s[:2]==['FSTATE',1])
    leave = next(s[1:] for s in f1[2:] if s[0]=='EXIT')
    return dict(reset=states['INTERNAL1_RESET'], panel_power=states['INTERNAL1_PANEL_POWER'],
                scan_clocks=clocks, exit_f1=leave)


def audit():
    aml = base.pinned(base.OUT/'dsi-work/stage-r1-10397.aml',base.DP_FIRMWARE)
    fw = base.fields(base.acpi_panel(aml))
    gpu = aml[aml.index(b'QCOMF18F'):aml.index(b'PCFG',aml.index(b'QCOMF18F'))]
    names = [name.decode() for name in re.findall(rb'RESOURCE\x00\x0d(\w+)\x00\x0dDISPLAY\x00',gpu)]
    check(names==['MDP_REGS','VSYNC_INTERRUPT'], 're-audit GPIO resources')
    check(fw['DisplayResetGpio']=='98' and fw['DSILP11AtInit']=='True' and
          fw['DSIControllerMapping'].split()==['00','01'], 'unexpected PCFG')
    blob = base.pinned(base.GPU/'02-Y700PlatformDisplay/qcdxkmext8750_piano.bin',base.EXT)
    kmd = base.pinned(base.GPU/'01-Adreno830/qcdxkm8750.sys',base.KMD)
    tags = {}
    for key,offset in [('DSILP11AtInit',0x1d8),('DSIInitMasterTime',0x254)]:
        kind,limit,addr = base.tag_info(kmd,key)
        check((kind,limit,addr)==(2,4,0x1403e71b0+offset),key)
        tags[key] = dict(type=kind,bytes=limit,offset=hex(offset))
    check(all(key not in kmd for key in (b'DisplayResetInfo',b'DisplayResetGpio')), 'review reset mapping')
    for key in ('Display1Reset1Info','Display1Power1Info','Display1Power2Info','Display1Power3Info'):
        check(base.tag_info(kmd,key)[:2]==(1,64),key)
    return dict(display_resources=names, acpi_lp11=fw['DSILP11AtInit'], acpi_reset=fw['DisplayResetGpio'],
                kmd_inputs=tags, platform=power(blob),
                scope='Declared actions only. No physical reset, voltage, frequency or PLL lock measurement.')


if __name__=='__main__':
    print(json.dumps(audit(),indent=2))
