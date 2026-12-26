"""Offline .401 WPP analyzer for one Y700 display off/on session. No hardware access."""
import argparse
import json
from pathlib import Path
import struct
import sys

HERE = Path(__file__).resolve().parent
if not (HERE/'decode_dsi.py').exists():
    sys.path.insert(0,str(HERE.parent))
from decode_dsi import GUID, records

# Pinned .401 message 0x0d after link setup, 0x0e after its six-register read.
# No register at PHY+0x10 (clock dividers) is present in this message.
SIZES = {0x0a:8, 0x0d:6, 0x0e:7}
KEYS = ['phy_6b0','phy_024','phy_014','phy_140','host_004','host_120']


def extra(data):
    pos=0
    while True:
        idx=data.find(GUID,pos)
        if idx<0:
            return
        pos=idx+16
        if idx<8:
            continue
        size,header,msg,flags=struct.unpack_from('<4H',data,idx-8)
        if (header!=0x9000 or flags!=0xaa or msg not in SIZES or
                size!=40+4*SIZES[msg] or idx-8+size>len(data)):
            continue
        qpc,tid,pid=struct.unpack_from('<QII',data,idx+16)
        words=struct.unpack_from('<%dI'%SIZES[msg],data,idx+32)
        row=dict(qpc=qpc,tid=tid,offset=idx-8)
        if msg==0x0a:
            yield dict(row,kind='begin')
        elif words[0] in (0,1):
            if msg==0x0d:
                yield dict(row,kind='setup',link=words[0],result=words[-1])
            else:
                yield dict(row,kind='snapshot',link=words[0],
                           regs=dict(zip(KEYS,map(hex,words[1:]))))


def report(data):
    # These logman -ct perf ETLs use 64 KiB buffers and a fixed WMI header.
    if (len(data)<384 or struct.unpack_from('<I',data)[0]!=65536 or
            struct.unpack_from('<I',data,376)[0]!=1):
        raise ValueError('Expected Y700 performance counter ETL')
    hz=struct.unpack_from('<Q',data,360)[0]
    if hz!=19200000:
        raise ValueError('Unrecognized Y700 QPC frequency')
    def ms(a,b):
        return round((b['qpc']-a['qpc'])*1000/hz,4)
    rows=sorted([*extra(data),*records(data)],key=lambda e:(e['qpc'],e['offset']))
    def one(kind,link=None,**match):
        found=[e for e in rows if e['kind']==kind and (link is None or e['link']==link)
               and all(e.get(k)==v for k,v in match.items())]
        if len(found)!=1:
            raise ValueError(f'Expected a single off/on cycle, got {len(found)} of {kind} {link} {match}')
        return found[0]
    start=one('begin')
    links=[]
    for i in (0,1):
        before=one('read',i,cmd='0xa',phase=1)
        off=one('packet',i,dcs='display-off')
        setup=one('setup',i)
        snap=one('snapshot',i)
        on=one('packet',i,dcs='display-on')
        after=one('read',i,cmd='0xa',phase=2)
        packets=[e for e in rows if e['kind']=='packet' and e['link']==i
                 and start['qpc']<=e['qpc']<=after['qpc']]
        chain=[before,off,start,setup,snap,*packets,after]
        if (not packets or packets[0].get('dtype')!='0x39' or packets[0].get('cmd')!='0xff' or
            packets[0]['length']!=2 or on not in packets or
            len({x['tid'] for x in chain[2:-1]})!=1 or
            any(a['qpc']>b['qpc'] for a,b in zip(chain,chain[1:]))):
            raise ValueError('Incomplete or mixed link sequence')
        links.append(dict(link=i, setup_rc=setup['result'], snapshot=snap['regs'],
                          snapshot_qpc=snap['qpc'], start_to_snapshot_ms=ms(start,snap),
                          snapshot_to_first_write_ms=ms(snap,packets[0]),
                          resume_writes=len(packets),
                          tx_errors=sum(bool(p['status'] or p['transfer_status'] or p['hw']) for p in packets),
                          power_before=before['first'], power_after=after['first'],
                          power_after_status=after['status']))
    return dict(qpc_hz=hz,links=links,
                snapshot_gap_1_minus_0_ms=ms(one('snapshot',0),one('snapshot',1)),
                scope='Timestamps are WPP completion markers, not reset edges. Null power data is invalid. '
                      'A snapshot cannot prove PLL lock, panel power or a visible image.')


if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('etl',type=Path)
    print(json.dumps(report(parser.parse_args().etl.read_bytes()),indent=2))
