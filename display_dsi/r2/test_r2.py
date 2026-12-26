import unittest
from build_r2 import HERE,validate,init_bytes,build,sha,old

class TestR2(unittest.TestCase):
    def setUp(self):
        self.base,self.r2=build()

    def test_reproduce(self):
        self.assertEqual(self.base,(HERE/'Original.xml').read_bytes())
        self.assertEqual(self.r2,(HERE/'Wake-r2.xml').read_bytes())
        self.assertEqual(sha(self.r2),"7022e315bcfdc0f1df9e98af8fb1f3251bc5195f1b7237bc8e490d9354011e57")
        self.assertEqual(sha(init_bytes(self.r2)),"b09616141854bcecd50431488bcfa3d5871db1f76de5fa90a0e73be38bbc7623")
        self.assertTrue(sha(self.r2).upper() in (HERE/'Panel.ps1').read_text('ascii'))

    def test_reject_r1(self):
        with self.assertRaises(ValueError):
            validate(self.base,(old.HERE/'Wake-r1.xml').read_bytes())

    def test_reject_mutations(self):
        for old_bytes,new in [(b'FF 69',b'FF 78'),(b'39 FF 20',b'FD 03\n 39 FF 20'),
                              (b'FF 14',b'FF 10'),(b'FF 50',b'FF 51'),(b'05 28',b'05 10'),
                              (b'0x780000',b'0x900000'),(b'0 3000',b'0 5000'),
                              (b'05 29',b'05  29'),(b'<DSILanes>',b'<Extra>2</Extra><DSILanes>')]:
            with self.subTest(new=new), self.assertRaises(ValueError):
                validate(self.base,self.r2.replace(old_bytes,new))

if __name__=='__main__':
    unittest.main(verbosity=2)
