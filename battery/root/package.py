"""Package the root test build only. No firmware files."""
from pathlib import Path
import sys,zipfile,hashlib
from cryptography import x509
from cryptography.hazmat.primitives import hashes
here=Path(__file__).resolve().parent
out=here.parents[1]/'out'
stage=out/'battery-root-work/stage'
name='Y700-Battery-Root-v0.2.0.2'
folder=out/name
dest=out/(name+'.zip')
if folder.exists() or dest.exists(): raise SystemExit('Version already packaged.')
files={name:(stage/name).read_bytes() for name in ['RegisterBattery.exe','Y700BatteryCheck.exe','Y700-Test.cer',
       'Battery/Y700Battery.inf','Battery/Y700Battery.sys','Battery/y700battery.cat']}
assert b'ROOT\\Y700BATTERY' in files['Battery/Y700Battery.inf'] and b'0.2.0.2' in files['Battery/Y700Battery.inf']
cert=files['Y700-Test.cer']
digest=lambda s:hashlib.sha256(s).hexdigest()
thumb=x509.load_der_x509_certificate(cert).fingerprint(hashes.SHA1()).hex().upper()
files['README.md']=(here/'README.md').read_text(encoding='utf-8').replace('@CERT@',digest(cert).upper()).replace(
    '@THUMB@',thumb).replace('\n','\r\n').encode('utf-8-sig')
files['NOTICE.txt']=(here.parent/'vendor/LICENSE').read_bytes()
files['SHA256SUMS.txt']=''.join(f'{digest(data)}  {n}\n' for n,data in sorted(files.items())).encode()
folder.mkdir()
with zipfile.ZipFile(dest,'x',zipfile.ZIP_DEFLATED) as z:
    for n,b in files.items():
        f=folder/n; f.parent.mkdir(exist_ok=True); f.write_bytes(b)
        z.writestr(name+'/'+n,b)
with zipfile.ZipFile(dest) as z:
    assert z.testzip() is None and len(z.namelist())==len(files)
    for n,b in files.items(): assert z.read(name+'/'+n)==b==(folder/n).read_bytes()
print(dest,digest(dest.read_bytes()))
