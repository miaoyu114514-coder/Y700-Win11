"""Release only whitelisted test files. Do not archive any dump or raw hardware logs."""
from package import PIL, DIAG, ROOT, WORK, must, verify_body, sha256
from pathlib import Path
from zipfile import ZipFile, ZIP_DEFLATED
import subprocess,sys
import analyze

verify_body()
out = subprocess.check_output([sys.executable,'-B',str(ROOT/'adsp/replay.py')],text=True)
print(out)
old = (WORK/'results-old.txt').read_text()
new = (WORK/'results-new.txt').read_text()
must(old==new and len(new.splitlines())==9,"mock regression")
lines=(WORK/'trace-new.txt').read_text().splitlines()
must(len(lines)==9,"diagnostic trace count")
checks=['firmware: direct return','firmware: direct return','local: interrupted-call limit',
        'local: wait timeout','firmware: resume return','local: wait round limit',
        'local: busy limit','firmware: direct return','firmware: direct return']
for seq,line in enumerate(lines,1):
    diag=dict(x.split('=',1) for x in line.split()[2:])
    must(analyze.reason(diag)==checks[seq-1],"origin classification")
    must(int(diag['delivered'],16)==int(new.splitlines()[seq-1].split(':')[2])%(2**64),"returned code")
history=(WORK.parent/'dsi-work/r1-prepost.txt').read_text('utf-8-sig')
must(analyze.report(history.splitlines())==(17,1),"unexpected journal")
proof = out + "Nine mocked return paths agree, including return values, output registers and number of calls.\n"
proof += "No hardware failure injected. Not installed or live-tested.\n"
for directory in [PIL,DIAG]:
    cat=next(directory.glob("*.cat"))
    inf=next(directory.glob("*.inf"))
    sysfile=next(directory.glob("*.sys"))
    must(sha256(inf.read_bytes()).digest() in cat.read_bytes(),"INF catalog mismatch")
    for name in [cat.name,sysfile.name,directory.name]:
        must((WORK/'signcheck'/f'{name}.log').read_text().strip().endswith('Succeeded'),"check signatures first")
    proof+=f"{directory.name} test certificate and member hash checks passed with project root.\n"
(WORK/'Validation.txt').write_text(proof,encoding='utf8')
for directory,filename in [(PIL,'Y700-ADSP-PIL-Guard-5392.9000.0.7.zip'),(DIAG,'Y700-ADSP-TrEE-Diagnostic-5392.42.0.6.zip')]:
    paths={f.name:f for f in [ROOT/'adsp/README.md',ROOT/'adsp/Check-ADSP.ps1',ROOT/'adsp/analyze.py',WORK/'Validation.txt']}
    for ext in ('inf','sys','cat'):
        f,=directory.glob('*.'+ext)
        paths[directory.name+'/'+f.name]=f
    hashes=''.join(f'{sha256(p.read_bytes()).hexdigest()}  {name}\n' for name,p in paths.items())
    dest=WORK.parent/filename
    with ZipFile(dest,'w',ZIP_DEFLATED) as z:
        for name,p in paths.items(): z.write(p,name)
        z.writestr('SHA256SUMS.txt',hashes)
    with ZipFile(dest) as z:
        must(z.testzip() is None and len(z.namelist())==8,"bad archive")
        for name,p in paths.items():must(z.read(name)==p.read_bytes(),name)
    print(filename,sha256(dest.read_bytes()).hexdigest())
