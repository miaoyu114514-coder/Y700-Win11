"""Local replay and negative tests. No tablet access."""
import struct
import unittest
from build import (build, verify, pinned, fields, seq, acpi_panel, HERE, OUT, AUX, GPU,
                   OEM, KMD, FIRMWARE, DP_FIRMWARE, INIT, TERM, digest)
from decode_dsi import analyze, GUID


def message(msg, tick, *words):
    return struct.pack("<4H16sQII" + "I" * len(words), 40+4*len(words), 0x9000, msg,
                       0xaa, GUID, tick, 32, 123, *words)


class DriverTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.original, cls.trial = build()
        cls.kmd = pinned(GPU / "01-Adreno830/qcdxkm8750.sys", KMD)
        cls.base = acpi_panel(pinned(AUX / "live_dsdt.aml", FIRMWARE))
        cls.inputs = (OEM.read_text('ascii'), cls.base,
                      (AUX / 'y700_panel_nt36523.dtsi').read_text('utf8'), cls.kmd)

    def test_exact(self):
        self.assertEqual(self.trial.encode(), (HERE/'Wake-r1.xml').read_bytes())
        self.assertEqual(self.original.encode(), (HERE/'Original.xml').read_bytes())
        for key in (INIT, TERM):
            a, b = [seq(fields(text)[key]) for text in (self.base, self.trial)]
            self.assertEqual(*[[p for p in rows if p[0] not in (253, 255)] for rows in (a, b)])
        self.assertEqual(len(self.trial), 1836)

    def test_dp_firmware(self):
        old = pinned(AUX / "live_dsdt.aml", FIRMWARE)
        new = pinned(OUT / "dsi-work/stage-r1-10397.aml", DP_FIRMWARE)
        self.assertEqual(sum(new) % 256, 0)
        self.assertEqual(acpi_panel(new), self.base)
        self.assertEqual(new[new.index(b"PCFG"):new.index(b"\x08ECFG")],
                         old[old.index(b"PCFG"):old.index(b"\x08_CID", old.index(b"PCFG"))])
        self.assertIn(b'ROE1', new)

    def test_reject_mutations(self):
        for start, change in [('FD 03','FD 01'), ('FF 78','FF 69'), ('FF 50','FF 00'),
                              ('39 B3 40','39 B3 41'), ('0x780000','0x900000'),
                              ('<DSITransferRetryCntr>2','<DSITransferRetryCntr>3'),
                              ('05 28','05 10'), ('0 3000','0 5000'),
                              ('<DSILanes>','<DSILanes>3</DSILanes><DSILanes>')]:
            with self.subTest(change=change), self.assertRaises(ValueError):
                verify(self.original, self.trial.replace(start, change), *self.inputs)

    def test_driver_command_policy(self):
        # Optional read-only disassembly of the exact pinned driver, not part of installation.
        try:
            from capstone import Cs, CS_ARCH_ARM64, CS_MODE_ARM
        except ImportError:
            self.skipTest('capstone required for the optional driver check')
        md = Cs(CS_ARCH_ARM64, CS_MODE_ARM)
        def op(rva):
            off = rva - 0x1000 + 0x400  # .text in this file
            _, _, mnemonic, args = next(md.disasm_lite(self.kmd[off:off+4], rva))
            return mnemonic + " " + args
        for rva, expected in {
                0x19f110: "cmp w26, #0xff", 0x19f11c: "mov w8, #0x3e8",
                0x19f17c: "cmp w26, #0xfd", 0x19f188: "ands w8, w8, #3",
                0x19f190: "str w8, [x22, #0xc0]", 0x19f400: "ldr w9, [x22, #0xc0]",
                0x19f410: "ldr w9, [x24, #0x1dc]", 0x19f418: "cmp w9, #2",
                0x19f460: "tst w9, w21", 0x19f4ac: "cbnz w8, #0x19f474"}.items():
            self.assertEqual(op(rva), expected)
        self.assertEqual(self.kmd[0x34cff8:0x34d008], GUID)

    def test_github_reference(self):
        f = OUT / "dsi-work/panel-novatek-nt36536.c"
        if not f.exists():
            self.skipTest('local copy of the GitHub reference unavailable')
        import re
        self.assertEqual(digest(f.read_bytes()), '06d7174b864ee05213447ff798efaf10f7efd9bd35f66c8403e4a2db62e47918')
        text = f.read_text('utf8').split("static int csot_pp8807hb1_1_init_seq(")[1].split("return dsi_ctx->accum_err")[0]
        text = text.replace('MIPI_DCS_SET_PARTIAL_ROWS', '0x30')
        writes = [bytes(int(x.strip(), 0) for x in args.split(',')) for args in
                  re.findall(r'mipi_dsi_dcs_write_seq_multi\(dsi_ctx,\s*([^)]+)\);', text)]
        panel = [p[1:] for p in seq(fields(self.trial)[INIT]) if p[0] == 0x39]
        self.assertEqual(len(writes), 37)
        self.assertEqual(writes, panel)
        self.assertEqual(re.findall(r'mipi_dsi_msleep\(dsi_ctx, (\d+)\)', text), ['105','40'])


class TraceTest(unittest.TestCase):
    def test_packet_order_and_errors(self):
        data = b''.join(message(0x12, tick, link, 5, cmd, 1, 0, 0, 0, 0, 2)
                        for tick, cmd in [(30, 17), (40, 41), (10, 40), (20, 16)]
                        for link in (0, 1))
        data += message(0x1a, 41, 0, 0, 1, 0)
        r = analyze(data)
        self.assertEqual(r['packets'], 8)
        self.assertEqual(r['nonzero_records'], 1)
        self.assertEqual([c for t, link, c in r['dcs'] if link == 1],
                         ['display-off', 'sleep-in', 'sleep-out', 'display-on'])

    def test_no_false_hits(self):
        p = message(0x12, 1, 0, 5, 17, 1, 0, 0, 0, 0, 2)
        for data in (GUID, p[:-1], p[:4]+b'\x11'+p[5:], p[:6]+b'\0'+p[7:],
                     message(0x12, 0, 0, 0x39, 0x11, 2, 0, 0, 0, 0, 2)):
            self.assertEqual(analyze(data)["dcs"], [])

    def test_existing_boot(self):
        etl = AUX/'qcdx_wpp_dp3.etl'
        if not etl.exists():
            self.skipTest('boot ETL unavailable')
        r = analyze(etl.read_bytes())
        self.assertIn((1904, 3040, 120), r['modes'])
        self.assertEqual(r['dcs'], [])


if __name__ == "__main__":
    unittest.main(verbosity=2)
