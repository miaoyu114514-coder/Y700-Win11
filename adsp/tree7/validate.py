"""Check all synthetic runs and the read-only parser, then the signed driver."""
from generate import OUT,PKG,ROOT,HERE
from read_trace import read_groups,decode,describe
from hashlib import sha256
import sys
from zipfile import ZipFile,ZIP_DEFLATED

def check(flag, name):
    if not flag:
        raise ValueError(name)

def test():
    old=(OUT/'results-old.txt').read_bytes()
    new=(OUT/'results-new.txt').read_bytes()
    check(old==new and len([s for s in new.splitlines() if b':PRE ' in s])==14*20+1,'observed outputs')
    lines=(OUT/'trace-new.txt').read_text().splitlines()
    check(len(lines)==239*3,'diagnostic count')
    modes='direct direct interrupt-limit wait-timeout resume wait-round-limit busy-limit direct direct resume resume wait-timeout busy-limit interrupt-limit'.split()
    samples=[]
    for n in range(239):
        triple=lines[n*3:n*3+3]
        check(sum(len(x)+2 for x in triple[1:])<896,'append length')
        if n==238:
            check(all('#60 ' in s for s in triple),'96th request')
            triple=[s.replace('#60 ','#01 ') for s in triple]
        row,=decode(read_groups(triple)[0])
        v=row['diagnostic']
        scenario=n//17 if n<238 else 0
        check(v['result']==modes[scenario],'reason')
        expected=[{},dict(raw=-1),dict(irq=2000,raw=1),dict(sleeps=1,polls=2000,miss=2000,wq=0x80000000),
                  dict(resumes=1,raw=-1,first_raw=2),dict(resumes=63,sleeps=64),
                  dict(raw=-12,tries=20,retries=19,busy=20,x1=5,x2=6),
                  dict(raw=0,first_raw=-12,retries=1,busy=1),dict(irq=1),
                  dict(resumes=1,match=1,miss=1,polls=2),dict(poll_irq=1,irq=0),
                  dict(poll_err=2000,poll_x0=-1),dict(resumes=20,busy=20,tries=20),
                  dict(resumes=1,irq=2000)][scenario]
        check(all(v[k]==val for k,val in expected.items()),f'scenario {scenario}')
        samples.append(describe(row))
    (OUT/'mock-decoded.txt').write_text('\n'.join(samples)+'\n',encoding='ascii')
    check(len(samples)==239,'mock decode')
    check((OUT/'trace-old.txt').stat().st_size==0,'unexpected stderr')
    print('295 paired host simulations, 239 diagnostics, 14 scenarios. Target filters and cap checked.')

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
    inputs=[*files.values(),HERE/'README.md',HERE/'read_trace.py',HERE.parent/'joint_boot.py',HERE.parent/'analyze.py']
    names={('driver/' if f.parent==PKG else '')+f.name:f.read_bytes() for f in inputs}
    names['SHA256SUMS.txt']=''.join(f'{sha256(b).hexdigest()}  {name}\n' for name,b in names.items()).encode()
    path=OUT.parents[1]/'Y700-TrEE-Joint-Diagnostic-5392.42.0.7.zip'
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
