"""Sign two separate ARM64 lab builds locally. No machine trust-store or tablet changes."""
from __future__ import annotations
from datetime import datetime, timedelta, timezone
from hashlib import sha256
from pathlib import Path
import argparse
import json
import secrets
import subprocess
import sys
import tempfile
import zipfile

from cryptography import x509
from cryptography.hazmat.primitives import hashes,serialization
from cryptography.hazmat.primitives.asymmetric import rsa
from cryptography.hazmat.primitives.serialization import pkcs12
from cryptography.x509.oid import NameOID,ExtendedKeyUsageOID

root=Path(__file__).resolve().parents[1]
w=root/"out/wake-work"
stage=w/"stage"
sys.path.insert(0,str(root/"out/adsp-work/tooldeps"))
import pefile

layout={
    "W1":{"Bus":"Y7BtWake","Radio":"Y7Radio","Pon":"Y7Pon","Keys":"Y700Keys"},
    "RX":{"RootRx":"Y700Bt"}
}


def check(cond,text):
    if not cond:raise RuntimeError(text)


def run(*cmd):
    child=subprocess.run(cmd,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,cwd=root)
    msg=child.stdout.decode(errors="replace")
    if child.returncode:
        print(msg[-1200:])
        raise RuntimeError(f"{Path(cmd[0]).name} failed {child.returncode}")
    return msg


def hash_bytes(data):
    return sha256(data).hexdigest().upper()


def winpath(p):
    return str(p.relative_to(root)).replace("\\","/")


def verify_signature(path,pem,distro,cat=None):
    tool="out/adsp-work/signcheck/tools/usr/bin/osslsigncode"
    if not (root/tool).is_file():tool="osslsigncode"
    arguments=["wsl.exe","-d",distro,"--exec",tool,
               "verify","-CAfile",winpath(pem)]
    if cat:arguments+=["-catalog",winpath(cat)]
    result=run(*arguments,"-in",winpath(path))
    check("Succeeded" in result or "Signature verification: ok" in result,"verification failed")
    return result


def names_for(folder,name):
    return [name+".inf"]+([] if folder=="Radio" else [name+".sys"])


def verify_image(path):
    image=pefile.PE(str(path))
    check(image.FILE_HEADER.Machine==0xaa64 and image.OPTIONAL_HEADER.Subsystem==1,"ARM64 native image")
    check(image.OPTIONAL_HEADER.DllCharacteristics&0x4000,"control-flow guard missing")
    check(image.OPTIONAL_HEADER.DATA_DIRECTORY[4].Size>0,"signature missing")
    check(image.verify_checksum(),"invalid PE checksum")
    imports={i.dll.lower() for i in image.DIRECTORY_ENTRY_IMPORT}
    check(imports<={b"ntoskrnl.exe",b"wdfldr.sys",b"hal.dll",b"vhf.sys",b"aux_klib.dll",
                    b"ext-ms-win-ntos-auxklib-l1-1-0.dll"},f"unexpected imports {imports}")
    image.close()


def sign_family(family,args):
    group=layout[family]
    kit=args.wdk/"arm/c/bin/10.0.26100.0"
    signer=kit/"x64/signtool.exe"
    cat=kit/"x86/Inf2Cat.exe"
    key=rsa.generate_private_key(public_exponent=65537,key_size=3072)
    name=x509.Name([x509.NameAttribute(NameOID.COMMON_NAME,"TB322FU "+family+" local lab")])
    t=datetime.now(timezone.utc)
    cert=(x509.CertificateBuilder().subject_name(name).issuer_name(name).public_key(key.public_key())
            .serial_number(x509.random_serial_number()).not_valid_before(t-timedelta(hours=24))
            .not_valid_after(t+timedelta(days=120))
            .add_extension(x509.BasicConstraints(ca=False,path_length=None),True)
            .add_extension(x509.KeyUsage(True,False,False,False,False,False,False,False,False),True)
            .add_extension(x509.ExtendedKeyUsage([ExtendedKeyUsageOID.CODE_SIGNING]),False)
            .sign(key,hashes.SHA256()))
    cer=stage/("Y700-"+family+"-Test.cer")
    pem=w/(family+"-public.pem")
    cer.write_bytes(cert.public_bytes(serialization.Encoding.DER))
    pem.write_bytes(cert.public_bytes(serialization.Encoding.PEM))
    with tempfile.TemporaryDirectory(prefix="Y700-lab-") as temp:
        secret=secrets.token_hex(32)
        pfx=Path(temp)/"ephemeral.pfx"
        pfx.write_bytes(pkcs12.serialize_key_and_certificates(b"Y700",key,cert,None,
                       serialization.BestAvailableEncryption(secret.encode())))
        def sign(path):
            run(signer,"sign","/fd","sha256","/f",pfx,"/p",secret,path)
        for folder,stem in group.items():
            directory=stage/folder
            expected=names_for(folder,stem)
            # Reject extra drivers/keys/files instead of cataloging them by accident.
            allowed={n.lower() for n in expected+[stem+".cat"]}
            check(all(p.name.lower() in allowed and p.is_file() for p in directory.iterdir()),folder)
            if folder!="Radio":sign(directory/(stem+".sys"))
            run(cat,"/driver:"+str(directory),"/os:10_GE_ARM64","/uselocaltime")
            sign(directory/(stem.lower()+".cat"))
    check(not pfx.exists(),"private key temporary file cleanup failed")


def bundle(family,args):
    group=layout[family]
    cer=stage/("Y700-"+family+"-Test.cer")
    pem=w/(family+"-public.pem")
    files={cer.name:cer.read_bytes()}
    cert=x509.load_der_x509_certificate(cer.read_bytes())
    check(cert.public_bytes(serialization.Encoding.PEM)==pem.read_bytes(),"certificate mismatch")
    logs=[]
    for folder,stem in group.items():
        directory=stage/folder
        cat=directory/(stem.lower()+".cat")
        for file in names_for(folder,stem)+[cat.name]:
            path=directory/file
            payload=path.read_bytes()
            if file.endswith((".sys",".cat")):
                if file.endswith(".sys"):verify_image(path)
                logs.append(verify_signature(path,pem,args.distro))
            if file.endswith(".sys"):
                logs.append(verify_signature(path,pem,args.distro,cat))
            if file.endswith(".inf"):
                check(sha256(payload).digest() in cat.read_bytes(),"INF digest absent from catalog "+file)
            files[folder+"/"+file]=payload
    (w/(family+"-verify.log")).write_text("\n".join(logs),encoding="utf-8")
    docs=root/"wake"
    files["README.md"]=(docs/("README.md" if family=="W1" else "RootRx.md")).read_bytes()
    files["Read-WakeBoard.ps1"]=(docs/"Read-WakeBoard.ps1").read_bytes()
    files["test-results.txt"]=(w/"test-results.txt").read_bytes()
    if family=="W1":
        files["WakeTicket.ps1"]=(docs/"WakeTicket.ps1").read_bytes()
        files["board-check.json"]=(w/"board-check.json").read_bytes()
        files["hardware.json"]=(w/"hardware.json").read_bytes()
    files["SHA256SUMS.txt"]=("".join(hash_bytes(b)+"  "+name+"\r\n" for name,b in sorted(files.items()))).encode()
    path=root/"out"/("Y700-AuxOS-Wake-W1.zip" if family=="W1" else "Y700-BT-RootRx-0104.zip")
    with zipfile.ZipFile(path,"w",zipfile.ZIP_DEFLATED) as z:
        for name,payload in sorted(files.items()):z.writestr(name,payload)
    with zipfile.ZipFile(path) as z:
        check(len(files)==len(z.namelist()) and all(z.read(n)==v for n,v in files.items()),"archive check")
        check(not any(n.lower().endswith((".pfx",".key",".pem",".aml",".efi",".bin",".dmp")) for n in z.namelist()),"unexpected content")
    print(path.name,len(files),"items;",len(logs),"signature/catalog verifications")
    return dict(file=path.name,sha256=hash_bytes(path.read_bytes()),certificate=hash_bytes(cer.read_bytes()),
                expires=cert.not_valid_after_utc.isoformat(),
                hashes={k:hash_bytes(v) for k,v in files.items()})


def main():
    p=argparse.ArgumentParser()
    p.add_argument("--wdk",type=Path,default=Path.home()/".nuget/y700-wdk-26100")
    p.add_argument("--distro",default="AOSP")
    p.add_argument("--verify-only",action="store_true",help="Re-verify signed stage and repack documentation")
    args=p.parse_args()
    tests=(w/"test-results.txt").read_text()
    for b in ("combined 37161 bytes","10000 D2","17 splits","140 failure injection","held release"):
        check(b in tests,"host tests missing "+b)
    result={}
    for family in layout:
        if not args.verify_only:sign_family(family,args)
        result[family]=bundle(family,args)
    (w/"packages.json").write_text(json.dumps(result,indent=2)+"\n",encoding="utf-8")


if __name__=="__main__":
    main()
