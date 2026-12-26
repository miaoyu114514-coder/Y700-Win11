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
WORK=ROOT/'out/keys-work'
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
    d=OUT/'Keys'
    src=ROOT/'keys/Y700Keys.inf'
    (d/src.name).write_bytes(src.read_text().replace('\n','\r\n').encode('ascii'))
    bright=OUT/'Bright'
    f=ROOT/'keys/bright/Y700AuxBright.inf'
    (bright/f.name).write_bytes(f.read_text().replace('\n','\r\n').encode('ascii'))
    invoke(verif,'/w','/v',d/src.name,bright/f.name)
    key=rsa.generate_private_key(public_exponent=65537,key_size=3072)
    name=x509.Name([x509.NameAttribute(NameOID.COMMON_NAME,'TB322FU Side Buttons Test')])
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
        sign(d/'Y700Keys.sys')
        invoke(cat,f'/driver:{d}','/os:10_GE_ARM64')
        sign(d/'y700keys.cat')
        sign(bright/'Y700AuxBright.sys')
        invoke(cat,f'/driver:{bright}','/os:10_GE_ARM64')
        sign(bright/'y700auxbright.cat')
        sign(OUT/'RegisterKeys.exe')
if __name__=='__main__': main()
