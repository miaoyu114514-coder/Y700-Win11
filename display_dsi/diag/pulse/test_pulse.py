"""CPU-only regression tests. No network, driver loading or power operations."""
import struct
import unittest
import replay as p


class Recorder(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.fake = (p.OUT/"build/sim-pulse.bin").read_bytes()
        cls.gap = (p.OUT/"build/sim-gap.bin").read_bytes()

    def test_injected_reset(self):
        trace=p.parse(self.fake)
        shifts = [(e["from_ms"], e["pins"][0]["level"]) for e in trace["edges"]]
        self.assertEqual(shifts, [(0,"high"),(20,"low"),(31,"high"),(32,"low"),(35,"high")])
        self.assertEqual([b[0]-a[0] for a,b in zip(shifts[1:],shifts[2:])],[11,1,3])
        t=trace["first"]
        small=p.window(trace,t,t,t+10*19200)
        self.assertIsNone(small["excludes_11ms_low"])
        self.assertTrue(small["excludes_3ms_low"])
        full=p.window(trace,t,t,t+60*19200)
        self.assertFalse(full["excludes_11ms_low"])
        self.assertEqual(full["levels"]["98"],["high","low"])

    def test_unknown_or_missing(self):
        x=p.parse(self.gap)
        t=x["first"]
        self.assertEqual(x["changes"],1)
        total=p.window(x,t,t,t+p.HZ*2)
        self.assertEqual(total["levels"]["98"],["high"])
        self.assertFalse(total["excludes_11ms_low"])
        self.assertGreater(total["worst_bound_ms"],1000)
        none=p.window(x,t,t+p.HZ//4,t+p.HZ//2)
        self.assertEqual(none["count"],0)
        self.assertIsNone(none["levels"])
        self.assertFalse(none["excludes_11ms_low"])
        for cfg,raw in ((0x3c4,3),(0x1c0,3),(0x3c0,1),(0x3c0,2)):
            self.assertEqual(p.pin(98,cfg,raw)["level"],"unknown")

    def test_11ms_boundary(self):
        t=10*p.HZ
        trace=dict(ticks=[t,t+11*19200-1],widths=[0,1],index=[0,0],
                   edges=[dict(pins=[dict(level="high") for _ in range(5)])])
        self.assertFalse(p.window(trace,t,t,t+12*19200)["excludes_11ms_low"])
        trace["widths"][-1]=0
        self.assertTrue(p.window(trace,t,t,t+12*19200)["excludes_11ms_low"])
        trace["widths"][-1]=200
        self.assertFalse(p.window(trace,t,t,t+12*19200)["excludes_11ms_low"])

    def test_corrupted_data(self):
        for pos,val in [(0,0),(4,0),(16,111),(32,0),(36,513),(40,3),(48,2),(56,1),
                        (64,1),(68,0xffffffff),(108,0),(p.DATA,1),(p.DATA+8,0),(p.DATA+8,1)]:
            raw=bytearray(self.fake)
            struct.pack_into("<I",raw,pos,val)
            with self.subTest(pos=pos,val=val),self.assertRaises(ValueError):
                p.parse(raw)
        for raw in (b"",self.fake[:-4],self.fake+b"x",self.fake[:p.DATA]):
            with self.assertRaises(ValueError):
                p.parse(raw)


class ActualTrace(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.data,cls.test,cls.pulse,cls.syslog=p.load(p.OUT)
        cls.result=p.pair(cls.data,cls.pulse)

    def test_session(self):
        self.assertEqual(self.syslog["boot"],12946)
        self.assertEqual(self.syslog["start"][0],"13127")
        self.assertEqual(self.syslog["end"][0],"13131")
        self.assertEqual(self.test["count"],1233)
        self.assertEqual(self.pulse["count"],22610)
        self.assertEqual(self.pulse["changes"],1)
        self.assertEqual(self.pulse["edges"][0]["pins"],self.test["edges"][0]["pins"])
        self.assertEqual(self.test["reason"],1)
        self.assertEqual(self.pulse["reason"],2)

    def test_key_windows(self):
        w=self.result["windows"]
        self.assertEqual(w["wide"]["count"],6460)
        self.assertAlmostEqual(w["wide"]["worst_bound_ms"],7.237656)
        self.assertTrue(w["wide"]["excludes_11ms_low"])
        self.assertEqual(w["wake"]["count"],800)
        self.assertTrue(w["wake"]["excludes_11ms_low"])
        self.assertFalse(w["wake"]["excludes_3ms_low"])
        self.assertEqual(w["first_snapshot_to_first_write"]["count"],14)
        self.assertTrue(w["first_snapshot_to_first_write"]["excludes_3ms_low"])
        self.assertFalse(w["sleep_including_wake"]["excludes_11ms_low"])
        self.assertGreater(w["sleep_including_wake"]["worst_bound_ms"],24.5)
        self.assertEqual(w["wake"]["levels"],{str(n):["high"] for n in p.PINS})

    def test_completion(self):
        r=self.result["dsi"]
        self.assertEqual(r["wake_packets_per_link"],[40,40])
        self.assertEqual(r["logged_dcs_soft_reset_links"],[])
        self.assertEqual(r["wake_tx_errors"],0)
        self.assertEqual([x["status"] for x in r["pps"]],[0,0])
        self.assertEqual([x["first"] for x in r["sleep_reads"]],["0x9c"]*2)
        self.assertEqual([x["status"] for x in r["wake_reads"]],[6,6])
        self.assertEqual([x["first"] for x in r["wake_reads"]],[None,None])
        self.assertEqual([x["length_field"] for x in r["wake_reads"]],[16,16])
        self.assertIsNone(self.result["irq_samples"])
        self.assertIsNone(self.result["analog_voltage"])

    def test_wrong_qpc(self):
        with self.assertRaises(ValueError):
            p.pair(self.data,self.test)
        bad=dict(self.pulse,last=self.result["anchor"])
        with self.assertRaises(ValueError):
            p.pair(self.data,bad)
        with self.assertRaises(ValueError):
            p.pair(self.data[:-1],self.pulse)


if __name__=="__main__":
    unittest.main(verbosity=2)
