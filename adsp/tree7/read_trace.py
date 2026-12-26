"""Offline TrEE 5392.42.0.7 decoder. No live device commands."""
import argparse
import json
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
if not (HERE/'joint_boot.py').is_file():
    sys.path.insert(0,str(HERE.parent))
from joint_boot import calls, read_groups, signed

REQUIRED = ('smc target first_order order first_raw raw x1 x2 x3 delivered tries retries busy irq '
            'poll_irq sleeps resumes wq call polls poll_x0 seen flags more match miss poll_err '
            'poll_limit first100ns start100ns elapsed100ns total100ns').split()


def decode(group):
    rows = []
    for row in calls(group):
        item = group[row['seq']]
        diag = item.get('PAS1')
        if not diag or 'first_order' not in diag or row['rc'] is None:
            row['diagnostic'] = 'missing or legacy'
        else:
            v = {k:int(diag[k],16) for k in REQUIRED}
            if (v['target']!=int(item['PRE']['a0'],0) or v['order']<v['first_order'] or
                not 1<=v['tries']<=20 or v['retries']+1!=v['tries'] or
                v['busy']!=v['retries']+(diag['result']=='busy-limit') or
                v['match']+v['miss']+v['poll_err']!=v['polls'] or v['resumes']>v['sleeps'] or
                v['first100ns']>v['start100ns'] or v['total100ns']<v['elapsed100ns'] or
                row['info'].startswith('inconsistent')):
                raise ValueError('inconsistent diagnostic for '+row['name'])
            v['result']=diag['result']
            for k in ('raw','first_raw','poll_x0','delivered'):
                v[k]=signed('0x'+diag[k])
            row['diagnostic']=v
        rows.append(row)
    return rows


def describe(row):
    label = "#{seq:02X} {name} returned={rc}".format(**row)
    d = row['diagnostic']
    if isinstance(d,str):
        return label+' '+d
    return (label+' '+d['result']+
            ' first={first_raw} raw=({raw},{x1:#x},{x2:#x},{x3:#x}) order={first_order}..{order}'
            ' busy={busy} retries={retries} irq={irq} sleeps={sleeps} resumes={resumes}'
            ' wq={wq:#x} call={call:#x} polls={polls} hits={match} misses={miss} errors={poll_err}'
            ' poll_irq={poll_irq} poll_limit={poll_limit}'.format(**d)+
            (f" last_poll_x0={d['poll_x0']}" if d['polls'] else '')+
            (' last_valid=({seen:#x},{flags:#x},{more:#x})'.format(**d) if d['miss']+d['match'] else '')+
            f" total_ms={d['total100ns']/10000:.3f}")


if __name__=='__main__':
    cmd=argparse.ArgumentParser(description=__doc__)
    cmd.add_argument('file',type=Path)
    cmd.add_argument('--group',type=int,help='1-based epoch, default last')
    cmd.add_argument('--json',action='store_true')
    cmd.add_argument('--require-new',action='store_true',help='Require a complete normal startup sample')
    args=cmd.parse_args()
    data=args.file.read_bytes()
    lines=data.decode('utf-16' if data.startswith(b'\xff\xfe') else 'utf-8-sig').splitlines()
    groups=read_groups(lines)
    index=len(groups) if args.group is None else args.group
    if not 1<=index<=len(groups):
        cmd.error('no such group')
    rows=decode(groups[index-1])
    names={r['name'] for r in rows if isinstance(r['diagnostic'],dict)}
    if args.json:
        print(json.dumps(dict(group=index,rows=rows),indent=2))
    else:
        print(f'Group {index} of {len(groups)}. File order, use order fields for lock sequence.')
        for r in rows:
            print(describe(r))
    if args.require_new and (not {'adsp-start','cdsp-start','gpu-regs','gfx-start'}<=names or
                             any(not isinstance(r['diagnostic'],dict) for r in rows)):
        cmd.error('Missing joint records. Check actual driver, capture boundary and boot failures.')
