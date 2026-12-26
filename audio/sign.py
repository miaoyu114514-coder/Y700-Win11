"""Local-only per-build code signing. No changes to the host certificate stores."""
from pathlib import Path
from datetime import datetime, timezone, timedelta
import subprocess, tempfile, secrets, os, sys
from cryptography import x509
from cryptography.hazmat.primitives import hashes,serialization
from cryptography.hazmat.primitives.asymmetric import rsa
from cryptography.hazmat.primitives.serialization import pkcs12
from cryptography.x509.oid import NameOID,ExtendedKeyUsageOID
ROOT=Path(__file__).resolve().parents[1]
AUX='aux' in sys.argv[1:]
PAIR='pair' in sys.argv[1:]
PROBE='probe' in sys.argv[1:]
SPEAKER=AUX or 'speaker' in sys.argv[1:]
WORK=ROOT/'out/audio-work'
if PAIR: WORK=WORK/'stereo-0116'
if PROBE: WORK=WORK/'probe'
if AUX: WORK=WORK/'auxos'
elif SPEAKER: WORK=WORK/'speaker-only'
OUT=WORK/'stage'
base=Path(os.getenv('Y700_KITS', Path.home()/'.nuget/y700-wdk-26100'))
signtool=base/'arm/c/bin/10.0.26100.0/x64/signtool.exe'
cat=base/'arm/c/bin/10.0.26100.0/x86/Inf2Cat.exe'
verif=base/'host/c/tools/10.0.26100.0/x64/infverif.exe'

def invoke(*args):
    result=subprocess.run(args,stdout=subprocess.PIPE,stderr=subprocess.STDOUT)
    print(result.stdout.decode(errors='replace').strip())
    if result.returncode: sys.exit(f'{Path(args[0]).name} failed, rc={result.returncode}')

def main():
    dirs=[OUT/'Speaker']
    if PAIR:dirs.append(OUT/"Wifi")
    elif not (PROBE or SPEAKER):dirs.extend([OUT/'Battery',OUT/'Wifi'])
    for d in dirs:
        src=ROOT/'audio'/('probe.inf' if PROBE else 'Y700'+d.name+'.inf')
        if AUX:src=ROOT/'audio/auxos/Y700Speaker.inf'
        text=src.read_text()
        (d/('Y700'+d.name+'.inf')).write_bytes(text.replace('\n','\r\n').encode('ascii'))
    invoke(verif,'/w','/v',*[d/f'Y700{d.name}.inf' for d in dirs])
    key=rsa.generate_private_key(public_exponent=65537,key_size=3072)
    name=x509.Name([x509.NameAttribute(NameOID.COMMON_NAME,'TB322FU Speaker Probe' if PROBE else 'TB322FU Speaker Test')])
    now=datetime.now(timezone.utc)
    cert=(x509.CertificateBuilder().subject_name(name).issuer_name(name).public_key(key.public_key())
          .serial_number(x509.random_serial_number()).not_valid_before(now-timedelta(days=1)).not_valid_after(now+timedelta(days=180))
          .add_extension(x509.BasicConstraints(ca=False,path_length=None),True)
          .add_extension(x509.KeyUsage(True,False,False,False,False,False,False,False,False),True)
          .add_extension(x509.ExtendedKeyUsage([ExtendedKeyUsageOID.CODE_SIGNING]),False).sign(key,hashes.SHA256()))
    (OUT/'Y700-Test.cer').write_bytes(cert.public_bytes(serialization.Encoding.DER))
    (WORK/'test.pem').write_bytes(cert.public_bytes(serialization.Encoding.PEM))
    print('Local test certificate SHA256',cert.fingerprint(hashes.SHA256()).hex())
    with tempfile.TemporaryDirectory(prefix='y7-sign-') as tmp:
        path=Path(tmp)/'signing.pfx'; password=secrets.token_hex(24)
        path.write_bytes(pkcs12.serialize_key_and_certificates(b'Y700-pilot',key,cert,None,serialization.BestAvailableEncryption(password.encode())))
        def sign(file): invoke(signtool,'sign','/fd','sha256','/f',path,'/p',password,file)
        for d in dirs:
            sign(d/f'Y700{d.name}.sys')
            invoke(cat,f'/driver:{d}','/os:10_GE_ARM64')
            sign(d/f'y700{d.name.lower()}.cat')
        if not (SPEAKER or PAIR):sign(OUT/'RegisterSpeaker.exe')
        if not PROBE:
            (OUT/'SilentCheck.exe').write_bytes((WORK/'SilentCheck.exe').read_bytes())
            sign(OUT/'SilentCheck.exe')
if __name__=='__main__': main()
