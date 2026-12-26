"""Offline replay and rejection tests. No subprocess, SSH or driver start."""
import csv
import json
import struct
import tempfile
import unittest
from pathlib import Path

import board
import kmd_401
from sense import decode
import trace_401 as tr


class Board(unittest.TestCase):
    def test_android_wiring(self):
        data = board.report()
        self.assertEqual({n["gpio"] for n in data["android"]["lines"].values()}, set(decode.PINS))
        self.assertEqual(data["android"]["reset_level_ms"], [(0, 11), (1, 1), (0, 3), (1, 10)])
        self.assertTrue(data["android"]["lp11_init"])
        self.assertEqual(data["android"]["pll_names"], ["pll_byte_clk0", "pll_dsi_clk0"])
        self.assertEqual([x["backlight_active"]["from_bias_ms"] for x in data["android_wakes"]],
                         [225.483, 201.405])
        self.assertEqual(data["windows"]["boot"], "12734")
        self.assertEqual(len(data["windows"]["active_pep"]), 8)
        self.assertIsNone(data["physical_waveforms"])
        self.assertIsNone(data["measured_voltages"])

    def test_truncated_fdt(self):
        with self.assertRaises(ValueError):
            board.read_tree((board.ANDROID / "live.dtb").read_bytes()[:-1024])

    def test_verified_sites(self):
        data = kmd_401.verify()
        self.assertEqual(data["read_flags"], ["0x1010", "0x2010"])
        self.assertEqual(data["dispatch"][10], "0x3d6d4")
        with self.assertRaises(ValueError):
            kmd_401.verify(b"another build")


class Trace(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.report = tr.archive()
        cls.buf = tr.ARCHIVE["r4"][0].read_bytes()

    def test_framed_wpp(self):
        for key, result in self.report["cycles"].items():
            self.assertEqual([x["first"] for x in result["sleep_reads"]], ["0x9c", "0x9c"])
            self.assertEqual([x["status"] for x in result["wake_reads"]], [6, 6])
            self.assertEqual([x["first"] for x in result["wake_reads"]], [None, None])
            self.assertEqual(result["wake_packets"], 80)
            self.assertEqual(result["wake_tx_errors"], 0)
            self.assertEqual([(x["status"], x["raw_status"], x["hw"], x["remaining"])
                              for x in result["pps"]], [(0, 0, 0, 2)] * 2)
            self.assertEqual(result["init_return"], [0, 3, 0, 0])
            self.assertEqual(result["host_write_failure_messages"], 0)
            self.assertGreater(result["read0_to_read1_ms"], 120)
            self.assertGreater(result["init_to_read0_ms"], 140)
            self.assertIsNone(result["raw_irq_samples"])
            self.assertIsNone(result["physical_reset_edges"])
            self.assertIsNone(result["irq_delivery_count"])
            self.assertEqual([s["snapshot"]["host_120"] for s in result["setup"]], ["0x6343"]*2)
        self.assertEqual(self.report["cycles"]["r4"]["read0_to_read1_ms"], 146.6352)

    def test_raw_clock_groups(self):
        for item in self.report["cycles"].values():
            self.assertEqual([x["clock"] for x in item["clocks_wake"]],
                             ["pclk0", "byte0", "esc0", "pclk1", "byte1", "esc1"])
            self.assertEqual([x["src"] for x in item["clocks_wake"]], [1, 2, 0]*2)
            self.assertEqual([x["src"] for x in item["clocks_stop"]], [0]*6)
        for boot in self.report["handoff"].values():
            for group in boot["groups"]:
                self.assertEqual([x["src"] for x in group], [7, 7, 0]*2)
                self.assertEqual([x["update_at_log"] for x in group], [1, 1, 0]*2)

    def test_reject_tail_and_wrong_clock(self):
        for buf in (self.buf[:-1], self.buf[:360] + bytes(8) + self.buf[368:]):
            with self.assertRaises(ValueError):
                tr.cycle(buf)

    def test_corrupt_read_or_clock(self):
        events = sorted(tr.walk(self.buf), key=lambda e: e.qpc)
        for event in (tr.select(events, tr.GUID, 0x15)[-1], tr.select(events, tr.RCG, 0x11)[-1]):
            buf = bytearray(self.buf)
            buf[event.offset+8] ^= 1
            with self.assertRaises(ValueError):
                tr.cycle(buf)

    def test_ambiguous_pps(self):
        buf = bytearray(self.buf)
        e = next(e for e in tr.walk(buf) if e.provider == tr.GUID and e.mid == 0x12 and e.words[1] == 10)
        struct.pack_into("<I", buf, e.offset+52, 127)
        with self.assertRaisesRegex(ValueError, "PPS"):
            tr.cycle(buf)

    def test_export(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)
            tr.export(self.report, path)
            for filename, count in [("clock.csv", 72), ("transfer.csv", 3)]:
                with (path/filename).open(encoding="utf-8", newline="") as handle:
                    self.assertEqual(len(list(csv.DictReader(handle))), count)
            self.assertEqual(json.loads((path/"comparison.json").read_text())["cycles"]["r4"]["pps"],
                             self.report["cycles"]["r4"]["pps"])


class ScreenOn(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.base, cls.status = [(board.WORK/f"probe-{k}.txt").read_text(encoding="utf-8-sig")
                                for k in ("baseline", "status")]
        cls.buf = decode.extract(cls.base)

    def test_integrity(self):
        report = decode.verify_text(self.base, self.status)
        self.assertEqual(report["boot"], 12734)
        self.assertEqual(report["sha256"], "b5f6c435363b45115ff3cb6979bf578ff1c74854c0625c24a40c052756d3cf75")
        self.assertTrue(report["unchanged_at_samples"] and report["all_high_at_samples"])
        self.assertEqual([row["cfg"] for row in report["frames"][0]["pins"]], ["0x3c0"]+["0x3c3"]*4)
        self.assertEqual(report["frames"][-1]["ms"], 26.58125)
        self.assertIsNone(report["reset_pulse"])
        self.assertIsNone(report["measured_voltages"])

    def test_invalid_buffer(self):
        for pos in [0, 4, 8, 16, 24, 44, 48, 96, 104]:
            corrupt = bytearray(self.buf)
            corrupt[pos:pos+8] = bytes(8)
            with self.assertRaises(ValueError):
                decode.decode(corrupt)

    def test_pin_decoding(self):
        for cfg, io, expected in [(0x3c0, 0, "low"), (0x3c0, 1, "unconfirmed"),
                                  (0x3c0, 2, "unconfirmed"), (0x1c0, 3, "unconfirmed"),
                                  (0x3c4, 3, "unconfirmed")]:
            changed = bytearray(self.buf)
            struct.pack_into("<II", changed, 56, cfg, io)
            report = decode.decode(changed)
            self.assertEqual(report["frames"][0]["pins"][0]["state"], expected)
            self.assertFalse(report["all_high_at_samples"] or report["unchanged_at_samples"])

    def test_inactive_or_mismatched(self):
        for before, status in [
            (self.base.replace('"Blank":0', '"Blank":1'), self.status),
            (self.base, self.status.replace("Armed=False", "Armed=True")),
            (self.base, self.status.replace("Boot=12734", "Boot=12735")),
            (self.base, self.status.replace("Report=W", "Report=X")),
        ]:
            with self.assertRaises(ValueError):
                decode.verify_text(before, status)


if __name__ == "__main__":
    unittest.main(verbosity=2)
