"""Offline paired-capture integrity tests. No device access."""
import base64
import hashlib
import struct
import unittest
import compare_wake as compare
from sense import decode
from board import WORK


class PairedTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        root = WORK / "wake-12734"
        cls.reference = decode.recorded(WORK)
        cls.raw = compare.read(root / "after-wake-raw.txt")
        cls.stop = compare.read(root / "trace-stop.txt")
        cls.etl = (root / "private/Y700PanelWake12734.etl").read_bytes()
        cls.gpio = decode.extract(cls.raw)

    def test_replay(self):
        data = compare.paired(self.reference, self.raw, self.stop, self.etl)
        self.assertEqual(data["boot"], 12734)
        self.assertEqual(data["sleep_record"], 12916)
        self.assertEqual(data["wake_record"], 12921)
        self.assertAlmostEqual(data["sleep_seconds"], 12.645918)
        self.assertAlmostEqual(data["read1_completion_to_gpio_seconds"], 37.140806)
        self.assertTrue(data["all_sampled_pin_words_match"])
        self.assertIsNone(data["post_wake"]["reset_pulse"])
        self.assertIsNone(data["display"]["raw_irq_samples"])
        self.assertEqual([r["first"] for r in data["display"]["sleep_reads"]], ["0x9c"]*2)
        self.assertEqual([r["status"] for r in data["display"]["wake_reads"]], [6]*2)

    def test_reject_cross_boot_and_unclosed_state(self):
        for old, new in [("Boot=12734", "Boot=12946"), ("Attempt=12921", "Attempt=12922"),
                         ("Buffers Lost:         0","Buffers Lost:         1"), ("Armed=False","Armed=True"),
                         ("TraceActive=False","TraceActive=True"), ("ScreenOnBaseline=", "Other=")]:
            with self.subTest(old=old), self.assertRaises(ValueError):
                compare.paired(self.reference, self.raw, self.stop.replace(old, new), self.etl)

    def test_reject_stale_and_duplicate_text(self):
        for raw in (self.raw+self.raw, self.raw.replace('"OnCount":1','"OnCount":2'),
                    self.raw.replace('"Blank":0','"Blank":1'),
                    self.raw.replace("Wake=12921","Wake=12911")):
            with self.assertRaises(ValueError):
                compare.paired(self.reference, raw, self.stop, self.etl)

    def change(self, replacement):
        def b64(data):
            return base64.b64encode(data).decode()
        def sha(data):
            return hashlib.sha256(data).hexdigest().upper()
        return compare.paired(self.reference, self.raw.replace(b64(self.gpio),b64(replacement)),
                              self.stop.replace(sha(self.gpio),sha(replacement)),self.etl)

    def test_reject_replayed_or_wrong_time_data(self):
        baseline = decode.extract(compare.read(WORK / "probe-baseline.txt"))
        with self.assertRaises(ValueError):
            self.change(baseline)
        early = bytearray(self.gpio)
        for j in range(3):
            struct.pack_into("<q",early,48+56*j,100+j*100)
            struct.pack_into("<q",early,96+56*j,110+j*100)
        with self.assertRaisesRegex(ValueError, "QPC order"):
            self.change(early)

    def test_different_sample_is_visible(self):
        data = bytearray(self.gpio)
        struct.pack_into("<I", data, 60, 0)
        result = self.change(data)
        self.assertFalse(result["all_sampled_pin_words_match"])
        self.assertEqual(result["post_wake"]["frames"][0]["pins"][0]["state"], "low")

    def test_reject_corrupt_etl(self):
        with self.assertRaisesRegex(ValueError, "ETL integrity"):
            compare.paired(self.reference, self.raw, self.stop, self.etl[:-1])


if __name__ == "__main__":
    unittest.main(verbosity=2)
