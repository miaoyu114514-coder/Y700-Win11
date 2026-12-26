"""Summarise ADSP loader requests; group numbers are log epochs, not boot IDs."""
from pathlib import Path
import argparse
import re

def read_groups(lines):
    groups=[]
    for number,line in enumerate(lines,1):
        prefix=re.match(r'^(PRE |POST|PAS1) #([A-Fa-f0-9]+) (.*)$',line.strip())
        if not prefix: continue
        part=prefix[1].strip()
        seq=int(prefix[2],16)
        if part=='PRE' and seq==1: groups.append({})
        if not groups: continue
        row=groups[-1].setdefault(seq,{})
        if part in row:
            raise ValueError(f'Duplicate {part} at {number}. Recheck log boundaries')
        row[part]=dict(re.findall(r'(\w+)=([^\s]+)',prefix[3]))
        row[part+'Line']=number
    return groups

def reason(d):
    if not d: return 'legacy: origin unknown'
    raw=int(d['raw'],16)
    typ=d['result']
    if typ=='interrupt-limit' and raw==1: return 'local: interrupted-call limit'
    if typ=='wait-timeout' and raw==2: return 'local: wait timeout'
    if typ=='busy-limit': return 'local: busy limit'
    if typ=='wait-round-limit': return 'local: wait round limit'
    if typ in ('direct','resume') and d['delivered']==d['raw']:
        return 'firmware: '+typ+' return'
    return 'inconsistent trace; inspect manually'

def report(lines):
    groups=read_groups(lines)
    count=failed=0
    for n,group in enumerate(groups,1):
        for seq,x in group.items():
            pre=x.get('PRE',{})
            if int(pre.get('smc','0'),16)!=0x02000205 or int(pre.get('a0','0'),16)!=1:continue
            if 'POST' not in x:
                print(f'Group {n}: incomplete PRE without POST')
                continue
            count+=1
            post=x['POST']
            diag=x.get('PAS1')
            ret=int(post['x0'],16)
            if ret!=0:failed+=1
            label=reason(diag) if diag or ret else 'success'
            if diag and (int(diag['smc'],16)!=0x02000205 or int(diag['delivered'],16)!=ret):
                raise ValueError("Diagnostic does not match the PAS 1 request")
            print(f"Group {n} #{seq:02X} lines {x['PRELine']}/{x['POSTLine']} X0={post['x0']} X1={post['x1']} {label}")
            if diag:
                print('  last attempt order=%d elapsed_ms=%.3f retries=%d interrupts=%d polls=%d resume_requests=%d'%(
                    int(diag['order'],16),int(diag['elapsed100ns'],16)/10000,
                    int(diag['tries'],16)-1,int(diag['irq'],16),int(diag['polls'],16),int(diag['resumes'],16)))
    print(f'Groups={len(groups)} completed={count} nonzero_X0={failed}')
    return count,failed

if __name__=='__main__':
    ap=argparse.ArgumentParser(description=__doc__)
    ap.add_argument('log',type=Path)
    args=ap.parse_args()
    data=args.log.read_bytes()
    report(data.decode('utf16' if data.startswith(b'\xff\xfe') else 'utf-8-sig').splitlines())
