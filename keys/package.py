# SPDX-License-Identifier: BSD-2-Clause-Patent
import hashlib, os, sys, zipfile
from pathlib import Path
from cryptography import x509
from cryptography.hazmat.primitives import hashes
root=Path(__file__).resolve().parent.parent
w=root/'out/keys-work'
stage=w/'stage'
def digest(b):return hashlib.sha256(b).hexdigest().upper()
files={p:(stage/p).read_bytes() for p in ['Keys/Y700Keys.inf','Keys/Y700Keys.sys','Keys/y700keys.cat','RegisterKeys.exe','Y700-Test.cer']}
for name in ('Bright/Y700AuxBright.inf','Bright/Y700AuxBright.sys','Bright/y700auxbright.cat'):
    files[name]=(stage/name).read_bytes()
assert b'PASS lamp' in (w/'build.log').read_bytes()
files['Keys.ps1']=(root/'keys/Keys.ps1').read_bytes()
assert b'ROOT\\Y700KEYS' in files['Keys/Y700Keys.inf']
assert b'PASS 12000' in (w/'build.log').read_bytes()
for name in ['Keys/Y700Keys.sys','Bright/Y700AuxBright.sys','RegisterKeys.exe']:
    b=files[name]
    assert b[int.from_bytes(b[60:64],'little'):][:6]==b'PE\0\0\x64\xaa'
files['SHA256.txt']=''.join(f'{digest(b)}  {p}\r\n' for p,b in files.items()).encode()
cert=x509.load_der_x509_certificate(files['Y700-Test.cer'])
path=root/'out'/('Y700-AuxOS-Keys-'+sys.argv[1]+'.zip')
with zipfile.ZipFile(path,'x',compression=zipfile.ZIP_DEFLATED) as z:
    for p,b in files.items():z.writestr(p,b)
with zipfile.ZipFile(path) as z:assert z.testzip() is None and all(z.read(p)==b for p,b in files.items())
print(digest(path.read_bytes()),cert.fingerprint(hashes.SHA1()).hex().upper(),digest(files['Y700-Test.cer']),digest(files['Keys/Y700Keys.sys']))
