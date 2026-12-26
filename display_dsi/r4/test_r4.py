"""Run in the project root with python -B display_dsi/r4/test_r4.py."""
import struct
import unittest
from build_r4 import build, validate, HERE, old, init_bytes, sha, INIT_HASH
from platform_401 import audit, record
from trace_resume import report, extra

D=old.OUT/'dsi-work'


class R4Test(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.before,cls.after=build()
        cls.etl=(D/'r3/Y700R3Dsi11301.etl').read_bytes()

    def test_output(self):
        self.assertEqual(self.before,(HERE/'Wake-r3.xml').read_bytes())
        self.assertEqual(self.after,(HERE/'Wake-r4.xml').read_bytes())
        script=(HERE/'Panel.ps1').read_text('ascii')
        for v in (self.before,self.after):
            self.assertIn(sha(v).upper(),script)
        self.assertEqual(init_bytes(self.after),init_bytes((HERE.parent/'Original.xml').read_bytes()))
        self.assertEqual(sha(init_bytes(self.after)),INIT_HASH)

    def test_reject_unrelated_changes(self):
        for orig,new in [(b'FF 69',b'FF 78'),(b'FF 64',b'FF 20'),(b'0x780000',b'0x900000'),
                         (b'3000 1000',b'5000 1000'),(b'>1</DSILP',b'>True</DSILP'),
                         (b'>12</DSI',b'>12000</DSI'),(b'\n',b'\r\n')]:
            with self.subTest(orig=orig), self.assertRaises(ValueError):
                validate(self.before,self.after.replace(orig,new))
        with self.assertRaises(ValueError):
            validate(self.after,self.after)

    def test_platform(self):
        a=audit()['platform']
        self.assertEqual(a['panel_power'],{0:[],1:[],2:[]})
        self.assertEqual(a['reset'],{0:[],1:[]})
        self.assertEqual([v[1][2] for v in a['exit_f1'] if v[0]=='PMICVREGVOTE'],[880000,1200000,1800000])
        with self.assertRaises(ValueError):
            record(b'\x03\x00\x02\x00\x00\x00',0,6)

    def test_401_fields(self):
        # RVA in pinned ARM64 .text at raw offset 0x400, virtual offset 0x1000.
        k=old.pinned(old.GPU/'01-Adreno830/qcdxkm8750.sys',old.KMD)
        for rva,hexcode in {
            0x1a1d44:'a8da41b9c81a00b9',                # LP11 +1d8 -> +18
            0xfff34:'a81a40b91f05007161000054a00240b95f500194', # exactly 1
            0x1540dc:'09514291283e8052280500b9',          # controller branch
            0x1a1f6c:'885642b9687e00b9',                # master time +254 -> +7c
            0x1001f4:'83088052824201918108805260b2029118008052b0d4fc97',
            0xff368:'fc6203911400805259008052',           # +d8, minimum 2
            0xff410:'886b77b81f01196b1981991a',           # max with per-channel time
            0xff470:'e003192a19d8fc97',                   # wait before WPP snapshot
            0x1782c8:'087d8052007c081b',                  # ms -> us
            0x19fec0:'e1830791e003132a06e8fe97',          # register snapshot
            0x19ff0c:'c1018052',0x153e90:'000084d2'       # WPP id, link stride
        }.items():
            pos=rva-0xc00
            self.assertEqual(k[pos:pos+len(hexcode)//2].hex(),hexcode)

    def test_two_real_cycles(self):
        r2=report((D/'r2-10774/Y700R2Dsi10949.etl').read_bytes())
        r3=report(self.etl)
        self.assertAlmostEqual(r3['snapshot_gap_1_minus_0_ms'],4.3546)
        self.assertAlmostEqual(r3['links'][1]['snapshot_to_first_write_ms'],3.7929)
        for i in [0,1]:
            self.assertEqual(r2['links'][i]['snapshot'],r3['links'][i]['snapshot'])
            for ver in [r2,r3]:
                link=ver['links'][i]
                self.assertEqual(link['resume_writes'],40)
                self.assertEqual(link['tx_errors'],0)
                self.assertEqual(link['power_before'],'0x9c')
                self.assertEqual(link['power_after_status'],6)
                self.assertIsNone(link['power_after'])

    def test_bad_etl(self):
        snap=next(e['offset'] for e in extra(self.etl) if e['kind']=='snapshot')
        bad=bytearray(self.etl)
        struct.pack_into('<I',bad,snap+40,2)
        for buf in [bad,self.etl[:snap+50],self.etl+self.etl,b'',bytes(400)]:
            with self.assertRaises(ValueError):
                report(buf)


if __name__=='__main__':
    unittest.main(verbosity=2)
