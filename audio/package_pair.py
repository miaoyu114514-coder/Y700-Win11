"""Verify the local ARM64 pair against its bundled test certificate before packaging.
This is content/signature verification only. Never import a certificate on the host.
"""
from pathlib import Path
from hashlib import sha256
from struct import unpack_from
from asn1crypto import cms
from cryptography import x509
from cryptography.hazmat.primitives import hashes
from cryptography.hazmat.primitives.asymmetric import padding
import json,zipfile,argparse
cli=argparse.ArgumentParser()
cli.add_argument('--aux',action='store_true',help='Only the AuxOS staged PCM build')
aux=cli.parse_args().aux

src=Path(__file__).resolve().parent
root=src.parent
work=root/'out/audio-work'/('auxos' if aux else 'stereo-0116')
stage=work/'stage'
out=root/'out'/('Y700-AuxOS-Speaker-v0.1.4.1-pcm-r1.zip' if aux else 'Y700-Stereo-v0.1.1.6-offline.zip')
if out.exists():raise FileExistsError(out)
def check(ok,msg):
    if not ok:raise ValueError(msg)
def digest(b):return sha256(b).digest()
def hashhex(b):return digest(b).hex().upper()
certdata=(stage/'Y700-Test.cer').read_bytes()
cert=x509.load_der_x509_certificate(certdata)
thumbprint=cert.fingerprint(hashes.SHA1()).hex().upper()
files={'Y700-Test.cer':certdata}
report=[]
def verify(b,is_pe):
    if is_pe:
        pe=unpack_from('<I',b,60)[0]
        opt=pe+24
        check(b[:2]==b'MZ' and b[pe:pe+4]==b'PE\0\0' and unpack_from('<H',b,pe+4)[0]==0xaa64 and
              unpack_from('<H',b,opt)[0]==0x20b,'Not ARM64 PE32+')
        entry=opt+112+32
        off,size=unpack_from('<II',b,entry)
        check(off+size==len(b) and off>=entry+8,'Unexpected certificate table')
        image_hash=digest(b[:opt+64]+b[opt+68:entry]+b[entry+8:off])
        b=b[off+8:]
    ci=cms.ContentInfo.load(b)['content']
    content=ci['encap_content_info']
    check(content['content_type'].native==('1.3.6.1.4.1.311.2.1.4' if is_pe else '1.3.6.1.4.1.311.10.1'),'Unexpected content type')
    payload=content['content'].parsed.contents
    check(len(ci['signer_infos'])==1 and ci['certificates'][0].chosen.dump()==certdata,'Signer mismatch')
    signer=ci['signer_infos'][0]
    check(signer['digest_algorithm']['algorithm'].native=='sha256','Unexpected digest')
    attrs=signer['signed_attrs']
    check([a['values'][0].native for a in attrs if a['type'].native=='message_digest']==[digest(payload)],'Signed digest mismatch')
    cert.public_key().verify(signer['signature'].native,attrs.untag().dump(),padding.PKCS1v15(),hashes.SHA256())
    if is_pe:
        check(payload[-32:]==image_hash,'PE content mismatch')
        return image_hash
    return payload
manifest={'signer':thumbprint}
drivers=[('Speaker','0.1.1.6',r'ROOT\Y700AUDIO'),('Wifi','0.3.1.1',r'ACPI\YLEN7003')]
if aux:drivers=[('Speaker','0.1.4.1',r'ROOT\Y700AUDIO')]
version_date='12/25/2026' if aux else '12/24/2026'
for name,version,hwid in drivers:
    folder=stage/name
    sys=(folder/f'Y700{name}.sys').read_bytes()
    inf=(folder/f'Y700{name}.inf').read_bytes()
    cat=(folder/f'y700{name.lower()}.cat').read_bytes()
    check(('DriverVer='+version_date+','+version+'\r\n').encode() in inf and hwid.encode() in inf,'INF mismatch')
    catalog=verify(cat,False)
    check(verify(sys,True) in catalog and digest(inf) in catalog,'Missing catalog member')
    manifest[name.lower()]=hashhex(sys)
    files[f'{name}/Y700{name}.sys']=sys
    files[f'{name}/Y700{name}.inf']=inf
    files[f'{name}/y700{name.lower()}.cat']=cat
    report.append(f'PASS ARM64 Y700{name} {version}, embedded signature, catalog signature, INF and SYS membership')
silent=(stage/'SilentCheck.exe').read_bytes()
verify(silent,True)
manifest['silent']=hashhex(silent)
files['SilentCheck.exe']=silent
report.append('PASS ARM64 SilentCheck.exe embedded signature')
report.append('Local verification against included test certificate only. No trust store changes.')
report.append('Certificate SHA256 '+hashhex(certdata))
manifest_name='speaker-manifest.json' if aux else 'pair.json'
files[manifest_name]=(json.dumps(manifest,indent=2)+'\n').encode()
if aux:
    files['Test-Windows.ps1']=(src/'auxos/Test-Windows.ps1').read_bytes()
    files['Endpoint.cs']=(src/'auxos/Endpoint.cs').read_bytes()
    check(b'desktop 6404 periods' in (work/'tests.log').read_bytes(),'Missing desktop playback test')
    files['Test-Aux.ps1']=(src/'auxos/Test-Aux.ps1').read_bytes()
    files['README.md']=(src/'auxos/README.md').read_bytes()
    files['records/baseline.txt']=(work/'baseline.txt').read_bytes()
    check(b'Y700AuxSpeaker' in files['Speaker/Y700Speaker.inf'],'Expected independent service')
    check(b'PASS native PCM graph and drain:' in (work/'tests.log').read_bytes(),'Missing PCM graph loopback test')
    check(b'PASS AuxOS native VCM' in (work/'tests.log').read_bytes(),'Missing PCM test')
    check(b'PASS AuxOS control graph:' in (work/'tests.log').read_bytes(),'Missing AuxOS graph test')
else:
    files['Test-Stereo.ps1']=(src/'Test-Stereo.ps1').read_bytes()
    files['README.md']=(src/'PAIR.md').read_bytes()
for path in ['LICENSE','vendor/LICENSE','vendor/LICENSE-Microsoft','vendor/UPSTREAM','vendor/UPSTREAM-Wifi']:
    files[path]=(src/path).read_bytes()
for log in ['tests.log','permit.log']:
    data=(work/log).read_bytes()
    check(b'PASS' in data and b'FAIL' not in data and b'ERROR:' not in data,'Tests incomplete')
    files['records/'+log]=data
files['records/whea-0115.txt']=(work.parent/'tablet/whea-0115.txt').read_bytes()
files['records/verification.txt']=('\n'.join(report)+'\n').encode()
files['SHA256.txt']=''.join(f'{hashhex(data)}  {name}\r\n' for name,data in sorted(files.items())).encode()
with zipfile.ZipFile(out,'x',compression=zipfile.ZIP_DEFLATED) as zipout:
    for name,content in sorted(files.items()):zipout.writestr(name,content)
with zipfile.ZipFile(out) as z:
    check(z.testzip() is None and len(z.namelist())==len(files) and all(z.read(f)==b for f,b in files.items()),'Verify ZIP')
(work/manifest_name).write_bytes(files[manifest_name])
(work/'verification.txt').write_bytes(files['records/verification.txt'])
print(*report,sep='\n')
print(out,len(files),'files',hashhex(out.read_bytes()))
