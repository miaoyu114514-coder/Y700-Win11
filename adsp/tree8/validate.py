"""Host-only acceptance and signed release checks for the interrupt-bound change."""
import sys
from hashlib import sha256
from zipfile import ZipFile, ZIP_DEFLATED
from generate import HERE, OUT, PKG, ROOT, V7, compare, check
sys.path.insert(1, str(V7))
from read_trace import read_groups, decode
import re


def trace(name, count):
    lines=(OUT/name).read_text('ascii').splitlines()
    check(len(lines)==count*3,'trace count '+name)
    result=[]
    for i in range(count):
        chunk=lines[i*3:i*3+3]
        if chunk[0].startswith('PRE  #60 '):
            check(i==238 and all('#60 ' in x for x in chunk),'96th request')
            chunk=[s.replace('#60 ','#01 ') for s in chunk]
        check(sum(len(x)+2 for x in chunk[1:])<896,'append length')
        rec,=decode(read_groups(chunk)[0])
        check(isinstance(rec['diagnostic'],dict),'missing fields')
        result.append(rec['diagnostic'])
    return result


def test():
    compare()
    old,new=[re.split(r'\n(?=\d+:)',(OUT/f'results-v{v}.txt').read_text().rstrip()) for v in (7,8)]
    check(len(old)==len(new)==295,'host simulations')
    for n,(a,b) in enumerate(zip(old,new)):
        x,y=a.split(':'),b.split(':')
        if n//21 in (2,13):
            check(int(y[3])-int(x[3])==8000 and x[:3]==y[:3] and x[4:10]==y[4:10] and
                  x[11:]==y[11:],'only continuation count and request fingerprint may differ')
        else:
            check(a==b,'unexpected behavioral change in run '+str(n))
    old,new=[trace(f'trace-v{v}.txt',239) for v in (7,8)]
    for n,(a,b) in enumerate(zip(old,new)):
        if n//17 in (2,13):
            check(a['irq']==2000 and b['irq']==10000 and b['result']=='interrupt-limit','cap')
            a=dict(a,irq=10000)
        check(a==b,'unexpected log change '+str(n))
    check(new[3*17]['polls']==2000 and new[3*17]['result']=='wait-timeout','poll bound')
    check(new[5*17]['sleeps']==64 and new[5*17]['resumes']==63,'wait rounds')
    check(new[6*17]['busy']==20 and new[6*17]['retries']==19,'busy bound')
    for v,cap in ((7,2000),(8,10000)):
        tests=trace(f'boundary-v{v}.txt',30)
        rows=(OUT/f'boundary-v{v}.csv').read_text().splitlines()
        check(len(rows)==30,'boundary rows')
        for d,line in zip(tests,rows):
            path,count,steps,total,rc,polls=map(int,line.split(','))
            hit=count>=cap
            check(steps==min(count+1,cap) and d['delivered']==rc,'boundary '+line)
            if path==2:
                check(d['polls']==polls==1+hit and d['poll_limit']==int(hit) and
                      d['poll_irq']==min(count,cap) and d['irq']==rc==0,'poll isolation')
            else:
                check(d['irq']==min(count,cap) and d['resumes']==path and
                      d['raw']==int(hit) and rc==-int(hit),'direct or resumed '+line)
    print('PASS: 295 pairs, 239 diagnostic records per build. 30 boundary pairs for direct, resume and polling.')
    print('No change to WAITQ polls (2000), WAITQ rounds (64), busy attempts (20) or 96-record selection.')


def release():
    sys.path.insert(0,str(OUT.parent/'tooldeps'))
    import pefile
    files={f.name.lower():f for f in PKG.iterdir()}
    check(set(files)=={'y700tree.sys','y700tree.inf','y700tree.cat'},'unexpected driver files')
    image=pefile.PE(str(files['y700tree.sys']))
    check(image.FILE_HEADER.Machine==0xaa64 and image.OPTIONAL_HEADER.Subsystem==1 and
          image.generate_checksum()==image.OPTIONAL_HEADER.CheckSum,'signed ARM64 native image')
    check(sha256(files['y700tree.inf'].read_bytes()).digest() in files['y700tree.cat'].read_bytes(),'INF in catalog')
    for name in ('sys','cat','member'):
        check((OUT/(name+'.log')).read_text().strip().endswith('Succeeded'),'signature '+name)
    inputs=[*files.values(),HERE/'README.md',V7/'read_trace.py',HERE.parent/'joint_boot.py',HERE.parent/'analyze.py']
    names={('driver/' if f.parent==PKG else '')+f.name:f.read_bytes() for f in inputs}
    names['read_trace.py']=names['read_trace.py'].replace(b'5392.42.0.7 decoder', b'5392.42.0.7 / 5392.42.0.8 decoder')
    names['changes.diff']=(OUT/'changes.diff').read_bytes()
    names['SHA256SUMS.txt']=''.join(f'{sha256(b).hexdigest()}  {name}\n' for name,b in names.items()).encode()
    path=OUT.parents[1]/'Y700-TrEE-Joint-Diagnostic-5392.42.0.8.zip'
    with ZipFile(path,'w',ZIP_DEFLATED) as z:
        for name,data in names.items():
            z.writestr(name,data)
    with ZipFile(path) as z:
        check(z.testzip() is None and all(z.read(k)==v for k,v in names.items()),'packaging')
    print(names['SHA256SUMS.txt'].decode(),path,sha256(path.read_bytes()).hexdigest())

if __name__=='__main__':
    test()
    if '--release' in sys.argv:
        release()
