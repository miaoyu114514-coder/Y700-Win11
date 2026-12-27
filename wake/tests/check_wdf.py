"""Regression for W1 CM_PROB_FAILED_ADD, STATUS_WDF_EXECUTION_LEVEL_INVALID."""
from pathlib import Path
import re
root=Path(__file__).resolve().parents[1]
for path in ("pon/pon.c","bus/bus.c","pon/shared.c","pon/standby.c"):
    src=(root/path).read_text()
    start=src.index("static NTSTATUS add(WDFDRIVER ")
    s=src[start:]
    # KMDF rejects explicit ShareVector in EvtDevicePrepareHardware with 0xc0000184.
    assert not re.search(r"ShareVector\s*=\s*Wdf(?:True|False)",src)
    assert "wkIrqConfig(" in src and "WdfInterruptCreate(" in src
    def check(body):
        for hit in re.finditer(r'WdfWorkItemCreate\(&w,&a,',body):
            checkpoint=body.rfind("WDF_OBJECT_ATTRIBUTES_INIT(&a)",0,hit.start())
            if checkpoint<0 or ".ExecutionLevel=" in body[checkpoint:hit.start()]:
                raise ValueError("Work item must inherit WDF execution level")
    check(s)
    assert "WdfWorkItemCreate(&w,&a," in s
    assert s.rindex("a.ExecutionLevel=WdfExecutionLevelPassive;")>s.rindex("WdfWorkItemCreate(")
    assert s.rindex("a.ExecutionLevel=WdfExecutionLevelPassive;")<s.index("WdfTimerCreate(")
    bad=s.replace("WDF_WORKITEM_CONFIG w;", "a.ExecutionLevel=WdfExecutionLevelPassive; WDF_WORKITEM_CONFIG w;")
    try:check(bad)
    except ValueError:pass
    else:raise AssertionError("regression not detected")
src=(root/"pon/pon.c").read_text()
branch=src.split("if(p->mode==WkInspect){",1)[1].split("return STATUS_SUCCESS;",1)[0]
assert "releasePon(&p->bus);" in branch
assert not re.search(r"(?:ponArm|WdfInterruptCreate|VhfStart|WdfTimerStart|PoSetSystemState)\(",branch)
assert src.index("if(p->mode==WkInspect){")<src.index("WdfInterruptCreate(")
print("WDF: work item attributes inherit, passive timers, no-ticket idle and read-only exit checked")
src=(root/"pon/shared.c").read_text()
assert "c.WaitLock=d->lock" in src and "wkIrqConfig(&c,&r,WkDesktop," in src
assert "WkWake," not in src and "wkProof(TRUE,WkDesktop)" not in src
assert not re.search(r"\b(?:Vhf\w+|PoSetSystemState|wkIdle|ponArm|configPon|commandPon|ackPon)\(",src)
assert src.index("WdfTimerStart(")<src.index("pairStart(")
assert src.index("if(d->mode==WkInspect){")<src.index("WdfInterruptCreate(")
assert "disconnectPair(&d->hw);" in src.split("if(d->mode==WkInspect){",1)[1].split("return STATUS_SUCCESS;",1)[0]
arb=(root/"pon/arbiter.h").read_text()
assert arb.count("WRITE_REGISTER_ULONG(")==1 and "WRITE_REGISTER_ULONG(h->irq+2,(ULONG)bits);" in arb
assert arb.count("f.write(")==1 and "f.write(h->bus.f.client,0,0x1314,&data,1)" in arb
assert "f.clear(" not in arb and "n<16" in arb and "pairMask(bits)" in arb
print("W1C: default interrupt sharing, desktop only, watchdog before gate, fixed W1C targets, bounded APID readback")
src=(root/"pon/standby.c").read_text()
assert "c.WaitLock=d->lock" in src and "wkIrqConfig(&c,&r,WkWake," in src
assert "WdfDeviceStopIdle(dev,FALSE)" in src and not re.search(r'WdfDeviceStopIdle\([^)]*,\s*TRUE',src)
assert "WdfDeviceAssignSxWakeSettings" not in src and "wkIdle(dev,WkWake)" in src
assert src.count("PoSetSystemState(")==1 and "ES_USER_PRESENT|ES_DISPLAY_REQUIRED" in src
assert src.count("VhfReadReportSubmit(")==2 and "d->mode!=WkWake" in src
assert "mapPonIrq(&d->hw,d->mode==WkWake)" in src and "openPon(&d->hw.bus,dev,base,d->mode!=WkWake)" in src
assert src.index("if(d->mode==WkInspect){")<src.index("WdfInterruptCreate(")
assert not re.search(r'\b(?:ponArm|configPon|commandPon|ackPon|ZwShutdownSystem)\(',src)
assert all(("policy.EvtDevice"+cb+"=") in src for cb in ("ArmWakeFromS0","DisarmWakeFromS0","WakeFromS0Triggered"))
assert "d->mode==WkDesktop&&d->log.probe==ProbeComplete" in src
print("W2: passive wake IRQ, S0 only, nonblocking D0 references, private inspect and read-only power probe")
