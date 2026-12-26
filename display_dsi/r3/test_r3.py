"""Panel delta and readback regression tests. Do not require access to the tablet."""
import sys
import json
import struct
import unittest
from build_r3 import HERE, verify, old, sha, render, r2
import decode_dsi as decoder

class ProfileTests(unittest.TestCase):
    def setUp(self):
        self.prev=(HERE/"Wake-r2.xml").read_bytes()
        self.r3=(HERE/"Wake-r3.xml").read_bytes()

    def test_match(self):
        verify(self.prev,self.r3)
        self.assertEqual(sha(self.r3),'f5a0ec98a084649e33a27246732bbbf85b7189308b21a6523411001e7f46bc9f')
        self.assertIn(sha(self.r3).upper(),(HERE/"Panel.ps1").read_text("ascii"))
        self.assertEqual(r2.init_bytes(self.r3),r2.init_bytes((old.HERE/'Original.xml').read_bytes()))

    def test_reject(self):
        for bad in (self.prev, self.r3.replace(b"FF 64",b"FF 65"),self.r3.replace(b'05 28',b'05 10'),
                    self.r3.replace(b'FF 69',b'FF 78'),self.r3.replace(b'39 FF 20',b'FD 03\n 39 FF 20'),
                    self.r3.replace(b'0 3000',b'0 5000'),self.r3.replace(b'0x780000',b'0x900000')):
            with self.assertRaises(ValueError):
                verify(self.prev,bad)

    def test_historical(self):
        path=old.OUT/'dsi-work/r2-10774/Y700R2Dsi10949.etl'
        raw=old.pinned(path,'7793410cea0c55c5ab8c0c022ea606b616d5c149c29218a6f0209c3097a545a9')
        result=decoder.analyze(raw)
        self.assertEqual((result['packets'],result['tx_errors'],result['invalid_power_reads']),(84,0,2))
        self.assertEqual([(k['phase'],k['link'],k['status'],k['first']) for k in result['power_reads']],
                         [(1,0,0,'0x9c'),(1,1,0,'0x9c'),(2,0,6,None),(2,1,6,None)])
        self.assertEqual(result['nonzero_records'],2)
        (old.OUT/'dsi-work/r3/r2-with-reads.json').write_text(json.dumps(result,indent=2))

    def test_driver_layout(self):
        import capstone
        data=old.pinned(old.GPU/"01-Adreno830/qcdxkm8750.sys",old.KMD)
        md=capstone.Cs(capstone.CS_ARCH_ARM64,capstone.CS_MODE_ARM)
        for addr,inst in [(0x19c988,"mov w2, #6"),(0x19c994,"bl #0x19e748"),
                          (0x19c9bc,"mov w6, w0"),(0x19c9dc,"mov w1, #0x15"),
                          (0x19c9f4,"bl #0x165f0"),(0x1a0990,"cmp w0, #0x80c"),
                          (0x1a0998,"mov w0, #6")]:
            a,b,m,v=next(md.disasm_lite(data[addr-0xc00:addr-0xc00+4],addr))
            self.assertEqual(m+' '+v,inst)

    def test_no_false_read(self):
        def rx(status=0,length=1,hw=0,cmd=10):
            return struct.pack('<4H16sQII9I',76,0x9000,0x15,0xaa,decoder.GUID,123,0,0,2,0,cmd,
                               status,length,0x9c,0,hw,0)
        self.assertEqual(decoder.analyze(rx(cmd=35))['power_reads'],[])
        self.assertEqual(decoder.analyze(rx()[:-1])['power_reads'],[])
        for bad in (rx(hw=1),rx(length=0),rx(status=6,length=16)):
            self.assertIsNone(decoder.analyze(bad)['power_reads'][0]['first'])

if __name__=='__main__': unittest.main(verbosity=2)
