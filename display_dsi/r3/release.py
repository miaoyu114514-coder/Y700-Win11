"""Rebuild the R3 ZIP from a verified local build without device backups."""
from pathlib import Path
from zipfile import ZipFile,ZIP_DEFLATED
from hashlib import sha256
from build_r3 import HERE,verify
out=HERE.parents[1]/"out"
work=out/"dsi-work/r3"
verify((HERE/'Wake-r2.xml').read_bytes(),(HERE/'Wake-r3.xml').read_bytes())
files={'README.md':HERE/'README.md','decode_dsi.py':HERE.parent/'decode_dsi.py'}
for name in ['Panel.ps1','Wake-r2.xml','Wake-r3.xml','changes.diff']:
    files['Panel/'+name]=HERE/name
for name in ['Y700AuxBright.inf','Y700AuxBright.sys','y700auxbright.cat']:
    files['Bright/'+name]=work/'Bright'/name
digest=lambda p:sha256(p.read_bytes()).hexdigest()
if bytes.fromhex(digest(files['Bright/Y700AuxBright.inf'])) not in files['Bright/y700auxbright.cat'].read_bytes():
    raise ValueError("inf catalog mismatch")
manifest="".join(digest(f)+'  '+n+'\n' for n,f in files.items())
path=out/'Y700-AuxOS-DSI-Wake-401-r3.zip'
with ZipFile(path,'w',ZIP_DEFLATED) as z:
    for name,f in files.items(): z.write(f,name)
    z.writestr('SHA256SUMS.txt',manifest)
with ZipFile(path) as z:
    if z.testzip() or any(z.read(n)!=f.read_bytes() for n,f in files.items()): raise ValueError("bad archive")
print(path,digest(path))
