"""Read saved Y700 TrEE logs offline. Group numbers are not Windows boot IDs.

Usage: python -B adsp/joint_boot.py tree_pre_smc.txt [--details 26 27]
Keep WPP/DbgPrint timestamps separate. PRE/POST markers sit outside SmcMutex.
"""
import argparse
from collections import Counter
from pathlib import Path
from analyze import read_groups, reason

META, RELOC, AUTH, GPU, QUERY = 0x02000201, 0x02000202, 0x02000205, 0x02002801, 0x02002001
FIELDS = {
    'adsp-dtb-meta': (META, 36), 'adsp-dtb-map': (RELOC, 36),
    'cdsp-dtb-meta': (META, 37), 'cdsp-dtb-map': (RELOC, 37),
    'adsp-dtb': (AUTH, 36), 'cdsp-dtb': (AUTH, 37),
    'adsp-meta': (META, 1), 'adsp-map': (RELOC, 1), 'adsp-start': (AUTH, 1),
    'cdsp-meta': (META, 18), 'cdsp-map': (RELOC, 18), 'cdsp-start': (AUTH, 18),
    'gfx-meta': (META, 13), 'gfx-map': (RELOC, 13),
    'gpu-regs': (GPU, 11), 'gfx-start': (AUTH, 13), 'query': (QUERY, 0)
}
LOOKUP = {k: v for v, k in FIELDS.items()}


def signed(value):
    n = int(value, 0)
    if not 0 <= n < 1 << 64:
        raise ValueError('expected a 64-bit return value')
    return n - (1 << 64) if n >= 1 << 63 else n


def calls(group):
    result = []
    for seq, record in sorted(group.items(), key=lambda item: item[1].get('PRELine', 0)):
        if 'PRE' not in record:
            raise ValueError(f'unpaired POST or diagnostic #{seq:02X}')
        pre = record['PRE']
        name = LOOKUP.get((int(pre['smc'], 0), int(pre['a0'], 0)))
        if not name:
            continue
        post = record.get('POST')
        row = dict(name=name, seq=seq, before=record['PRELine'], after=record.get('POSTLine'),
                   rc=None, x1=None, x2=None, info='')
        if post:
            if row['after'] <= row['before']:
                raise ValueError('out-of-order PRE/POST for the same request')
            row.update(rc=signed(post['x0']), x1=int(post['x1'], 0), x2=int(post['x2'], 0))
            diag = record.get('PAS1')
            if diag:
                if (int(diag['smc'], 16) != int(pre['smc'], 0) or
                        int(diag['delivered'], 16) != int(post['x0'], 0)):
                    raise ValueError('mismatched diagnostic')
                row['info'] = reason(diag)
        result.append(row)
    return result


def summary(groups, details=()):
    totals = {key: Counter() for key in FIELDS}
    table = ['No. ' + ' '.join(FIELDS)]
    notes = []
    for i, group in enumerate(groups, 1):
        rows = calls(group)
        values = []
        for key in FIELDS:
            vals = [r['rc'] for r in rows if r['name']==key]
            totals[key].update(vals)
            values.append(','.join('?' if v is None else str(v) for v in vals) or '.')
        table.append(f'{i:3d} ' + ' '.join(values))
        if i in details:
            notes.append(f'\nGroup {i}: sequence (hex), PRE/POST line, operation, X0, X1, X2')
            for r in rows:
                detail = ('incomplete' if r['rc'] is None else
                          f"{r['rc']} {r['x1']:#x} {r['x2']:#x} {r['info']}".rstrip())
                notes.append(f"#{r['seq']:02X} {r['before']}/{r['after']} {r['name']} {detail}")
    table.append('\n. absent, ? incomplete. Counts refer to recorded requests, not hardware attempts.')
    for key in FIELDS:
        table.append(f'{key} {dict(totals[key])}')
    return '\n'.join(table + notes)


if __name__ == '__main__':
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('log', type=Path)
    ap.add_argument('--details', nargs='*', type=int, default=[])
    args = ap.parse_args()
    data = args.log.read_bytes()
    text = data.decode('utf-16' if data.startswith(b'\xff\xfe') else 'utf-8-sig')
    groups = read_groups(text.splitlines())
    if not groups or any(n<1 or n>len(groups) for n in args.details):
        ap.error('missing log groups or requested group out of range')
    print(summary(groups,args.details))
