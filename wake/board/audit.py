"""Read only the captured board data, source references and the user's existing Piano binaries."""
import sys
from pathlib import Path
from hashlib import sha256
from collections import Counter
import json
import re
import struct

root=Path(__file__).resolve().parents[2]
sys.path.insert(0,str(root/'out/adsp-work/tooldeps'))
import capstone
import pefile

work=root/"out/wake-work"
ref=work/"ref"
drv=root/"out/piano-base-inspect/Drivers/Base"
private=root/"out/dsi-work/r5/private/r5a-13476/epoch2-13842/wake-13842/standby"


def must(ok,reason):
    if not ok:raise ValueError(reason)


def digest(file):
    return sha256(file.read_bytes()).hexdigest()


def piano_calls(pe):
    # 1.0.8750.22 only. Pair loads of the KMDF dispatch table and function pointers.
    # This is a list of direct dispatch sites, never proof of execution or absence.
    wdk=Path.home()/".nuget/y700-wdk-26100/arm/c/Include/wdf/kmdf/1.33/wdffuncenum.h"
    names={8*int(i):n for n,i in re.findall(r"(\w+)TableIndex\s*=\s*(\d+)",wdk.read_text())}
    md=capstone.Cs(capstone.CS_ARCH_ARM64,capstone.CS_MODE_LITTLE_ENDIAN)
    md.skipdata=True
    hits=Counter()
    for sec in pe.sections:
        if not sec.Characteristics&0x20000000:continue
        code=list(md.disasm(sec.get_data(),sec.VirtualAddress))
        pages={}
        for i,x in enumerate(code):
            if x.mnemonic=="adrp":
                reg,page=x.op_str.split(", ")
                pages[reg]=int(page[1:],0)
            m=re.fullmatch(r"(x\d+), \[(x\d+), #0x368\]",x.op_str)
            if not (x.mnemonic=="ldr" and m and pages.get(m[2])==0xc000):continue
            for nxt in code[i+1:i+18]:
                if nxt.mnemonic in ("b","bl","blr"):break
                load=re.fullmatch(r"x\d+, \["+m[1]+r"(?:, #(.*?))?\]",nxt.op_str)
                if nxt.mnemonic=="ldr" and load:
                    hits[names.get(int(load[1] or "0",0),"unresolved")]+=1
                    break
    relevant=["WdfDeviceAssignS0IdleSettings","WdfDeviceSetPowerCapabilities","WdfPdoInitAllocate",
              "WdfPdoInitAddCompatibleID","WdfPdoInitSetEventCallbacks","WdfInterruptCreate","WdfDeviceIndicateWakeStatus"]
    return dict(direct_sites=sum(hits.values()),calls={n:hits[n] for n in relevant})


def main():
    def one(pattern):
        file,=drv.glob(pattern)
        return file
    bt=one("pianowcnbluetooth*/*.sys")
    spmi=one("qcspmi*/*.sys")
    gpio=one("qcpmicgpio*/*.sys")
    known,=(root/"out/y700-sm8750-base/Drivers").glob("qcpmicgpio*/*.sys")
    dt=(root/"out/auxos-y700/y700_auxos_dp.dts").read_text()
    dsdt=(private/"DSDT.dsl").read_text(encoding="utf-8-sig")
    must(digest(bt)=="cfd800c785748542b23d442f697a61b13a5d5167d46fdbcec6e4fdec7bce8d0d","Piano BT version")
    must(digest(spmi)=="6be70885631934312efe7c0699b88f613f61d8f246df6db2c916ad1100c5505f","SPMI version")
    must(digest(gpio)==digest(known)=="c45f6ee522615d6a474c364a4685777fca651845353e6e9b556558d98df7d427",
         "PMIC GPIO identity")
    before=(private/"board-w1.txt").read_text(encoding="utf-8-sig")
    must("qcspmi Running" in before and digest(spmi).upper() in before,"SPMI mismatch with the actual tablet")
    must("qcpmicgpio8750+0x1efc" in (root/"out/keys-work/pnp-ctx.txt").read_text(errors="replace"),"prior dump")
    pe=pefile.PE(str(bt)); image=pe.get_memory_mapped_image()
    for symbol in ("MS_BTHX_BTHMINI","QCA_SHB\\UART_H4"):
        must(symbol.encode("utf-16-le") in image,symbol)
    calls=piano_calls(pe)
    must(calls["calls"]["WdfPdoInitAllocate"] and calls["calls"]["WdfPdoInitSetEventCallbacks"],"unexpected Piano layout")
    pe=pefile.PE(str(spmi))
    must(pe.OPTIONAL_HEADER.SizeOfImage==0x11000,"SPMI image size")
    funcs=dict(read="0x13a0",write="0x16a0",rmw="0x19a0",enable="0x1ca0",disable="0x1e80",
               clear="0x2240",pending="0x2060",enabled="0x2420")
    # The SPMI query interface constructor packs four pairs into the table.
    mem=pe.get_memory_mapped_image()
    md=capstone.Cs(capstone.CS_ARCH_ARM64,capstone.CS_MODE_LITTLE_ENDIAN)
    regs={};slots={}
    for i in md.disasm(mem[0x3eec:0x3f50],0x3eec):
        args=i.op_str.split(", ")
        if i.mnemonic=="adrp":regs[args[0]]=int(args[1][1:],0)
        if i.mnemonic=="add" and args[1] in regs and args[2].startswith("#"):
            regs[args[0]]=regs[args[1]]+int(args[2][1:],0)
        if i.mnemonic=="stp" and args[2]=="[sp":
            where=int(args[3][1:-1],0)-256
            slots[where]=regs.get(args[0]);slots[where+8]=regs.get(args[1])
    for idx,offset in enumerate(funcs.values()):
        must(slots[0x28+idx*8]==int(offset,0),"unexpected SPMI v1 dispatch slot")
    def cells(s):
        return [int(k,0) for k in s.split()]
    ranges=cells(re.search(r"qcom,pdc-ranges = <(.*?)>;",dt)[1])
    def map_pdc(pin):
        gic,=[base+pin-start+32 for start,base,count in zip(*[iter(ranges)]*3)
              if start<=pin<start+count]
        return gic
    rxpdc=int(re.search(r"\{\s*27,\s*(\d+)\s*\}",(ref/"pinctrl-sm8750.c").read_text())[1])
    key=cells(re.search(r'pwrkey \{[^}]*?interrupts = <(.*?)>',dt)[1])
    uart=cells(re.search(r'serial@898000 \{[^}]*?interrupts = <(.*?)>',dt)[1])
    pmic=cells(re.search(r'spmi@c400000 \{[^}]*?interrupts-extended = <(.*?)>',dt)[1])
    must(key==[0,0x13,7,3] and uart==[0,461,4] and pmic[1:]==[1,4],"DTS mismatch")
    must(rxpdc==84 and map_pdc(1)==778 and map_pdc(rxpdc)==592,"routing mismatch")
    must("0x0000030A," in dsdt and "0x014F" in dsdt and "Device (BTH0)" not in dsdt,"namespace mismatch")
    must("0x000001ED," not in dsdt,"existing UART interrupt owner")
    must("IRQ Resources:" in (private/"board-irq-w1.txt").read_text(encoding="utf-8-sig"),"IRQ inventory")
    evidence=dict(board="TB322FU SM8750 AuxiliaryOS",boot=14000,
        piano=dict(bluetooth_sha256=digest(bt),wdf=calls,compatible="MS_BTHX_BTHMINI",
            pmic_gpio_sha256=digest(gpio),pmic_same_as_previous=True),
        spmi=dict(sha256=digest(spmi),size=0x11000,slots=funcs),
        pon=dict(sid=key[0],peripheral=hex(key[1]),bit=key[2],pin=0x14f,pdc=pmic[1],intid=map_pdc(pmic[1])),
        bluetooth=dict(uart14_spi=uart[1],intid=uart[1]+32,rx_gpio=27,rx_pdc=rxpdc,
             rx_pdc_candidate_intid=map_pdc(rxpdc),pdc_routed_by_w1=False),
        reference_hashes={p:digest(ref/p) for p in ("pinctrl-sm8750.c","aux-bluetooth-qcom-wcn-acpi.c",
            "aux-qcom-spmi-pmic-arb-acpi.c","hcibus-pdo.c","spmi-pmic-arb.c","mi-bluetooth.md")})
    (work/"hardware.json").write_text(json.dumps(evidence,indent=2)+"\n")
    print("Matched Piano, SPMI slots, SPMI PDC 1 / 778, UART14 / 493, candidate RX 27 / PDC 84 / 592")
    print(calls)


if __name__=="__main__":
    main()
