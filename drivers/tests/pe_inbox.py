"""Copy the matching inbox KMDF HID metadata into a disposable WinPE VM, not the delivered driver."""
import hivex,sys,os
from pathlib import Path
assert Path.cwd().parent==Path('/tmp') and Path.cwd().name.startswith('y7-pe.')
src=hivex.Hivex(sys.argv[1]); dest=hivex.Hivex('SYSTEM',write=True)
def copy(s,d):
    for v in src.node_values(s):
        t,value=src.value_value(v)
        dest.node_set_value(d,dict(key=src.value_key(v),t=t,value=value))
    for child in src.node_children(s):
        name=src.node_name(child)
        copy(child,dest.node_get_child(d,name) or dest.node_add_child(d,name))
for path in ('DriverDatabase/DriverInfFiles/mshidkmdf.inf', 'DriverDatabase/DriverPackages/mshidkmdf.inf_arm64_7c5613d8edf33056', 'ControlSet001/Services/mshidkmdf'):
    s=src.root(); d=dest.root()
    for part in path.split('/'):
        s=src.node_get_child(s,part); assert s
        d=dest.node_get_child(d,part) or dest.node_add_child(d,part)
    copy(s,d)
if os.getenv('Y700_VM_MODE')=='inventory':
    # Supply a SystemPartition hint only in this disposable RAM disk's offline SYSTEM.
    setup=dest.node_get_child(dest.root(),'Setup') or dest.node_add_child(dest.root(),'Setup')
    dest.node_set_value(setup,dict(key='SystemPartition',t=1,value='\\Device\\HarddiskVolume1\0'.encode('utf-16le')))
dest.commit('SYSTEM.vm')
