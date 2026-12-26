"""Package the separate battery pilot. No VM fixtures, private keys or other drivers."""
from pathlib import Path
from cryptography import x509
from cryptography.hazmat.primitives import hashes
import sys,zipfile,hashlib,re
src=Path(__file__).resolve().parent
out=src.parent/'out'
stage=out/'battery-work/stage'
name=sys.argv[1] if len(sys.argv)>1 else 'Y700-Battery-v0.1'
if not re.fullmatch(r'Y700-Battery-[a-zA-Z0-9_.-]+',name): raise ValueError(name)
folder=out/name
archive=out/(name+'.zip')
if folder.exists() or archive.exists(): raise SystemExit("Select a new package name")
items={'CERT':'Y700-Test.cer','SYS':'Battery/Y700Battery.sys','CAT':'Battery/y700battery.cat',
       'INF':'Battery/Y700Battery.inf','EXE':'Y700BatteryCheck.exe','EFI_HASH':'Boot/Y7Battery.efi'}
def sha(data):return hashlib.sha256(data).hexdigest()
files={}
tokens={}
for key,path in items.items():
    data=(stage/path).read_bytes()
    files[path if key!='CERT' else 'Y700-Battery-Test.cer']=data
    tokens[key]=sha(data).upper()
tokens['THUMB']=x509.load_der_x509_certificate(files['Y700-Battery-Test.cer']).fingerprint(hashes.SHA1()).hex().upper()
for path in ['Install-Battery.ps1','Prepare-Boot.ps1','README.md']:
    text=(src/path).read_text(encoding='utf-8-sig')
    for k,v in tokens.items():text=text.replace('@'+k+'@',v)
    assert not re.search(r'@[A-Z_]+@',text)
    files[path]=text.replace('\n','\r\n').encode('utf-8-sig')
files['NOTICE.txt']=(src/'vendor/LICENSE').read_bytes()
files['SHA256SUMS.txt']=''.join(f'{sha(data)}  {n}\n' for n,data in sorted(files.items())).encode('utf-8')
folder.mkdir()
with zipfile.ZipFile(archive,'x',zipfile.ZIP_DEFLATED) as z:
    for n,data in files.items():
        f=folder/n; f.parent.mkdir(exist_ok=True); f.write_bytes(data)
        z.writestr(name+'/'+n,data)
with zipfile.ZipFile(archive) as z:
    assert not z.testzip() and len(z.namelist())==len(files)
    for n,data in files.items():assert z.read(name+'/'+n)==data==(folder/n).read_bytes()
print(archive,sha(archive.read_bytes()))
