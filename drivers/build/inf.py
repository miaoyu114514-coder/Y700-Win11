from pathlib import Path

def emit():
    here=Path(__file__).resolve().parent
    for module,hid,desc in [('Touch','YLEN7001','NT36536 Touchscreen'),('Backlight','YLEN7002','AW99706A Backlight')]:
        f='HKR,,LowerFilters,0x00010000,"vhf"\n' if module=='Touch' else ''
        inf=(here/'board.inx').read_text().replace('@NAME@',module).replace('@HID@',hid).replace('@DESC@',desc).replace('@FILTER@',f)
        out=here.parents[1]/'out/drivers-work/stage'/module/f'Y700{module}.inf'
        out.write_bytes(inf.replace('\n','\r\n').encode('ascii'))
if __name__=='__main__': emit()
