"""Unit tests for tools/factory_image.py.

Faked build directories as in test_flash_plan.py. Checks that every region
of the image lies where the partition table puts it, that the settings
area is blank, that otadata holds both entries, that nothing overlaps or
passes the flash size, and the cut into pieces.

Run: python3 test/host/tools/test_factory_image.py [-v]
"""

import contextlib
import importlib.util
import io
import os
import sys
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, "..", "..", "..")
sys.path.insert(0, HERE)
import test_flash_plan as tfp  # noqa: E402
import test_layout as tl  # noqa: E402

_spec = importlib.util.spec_from_file_location("factory_image", os.path.join(ROOT, "tools", "factory_image.py"))
factory_image = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(factory_image)
flash_plan = tfp.flash_plan


class FactoryImageTest(tfp.Fixture):
    def pair(self, app_size=0x200000, rcv_size=0xC0000, rows=tl.LAYOUT_B):
        return (self.build("b", "aptx_bridge", rows=rows, app_size=app_size),
                self.build("r", "aptx_recovery", rows=rows, app_size=rcv_size))

    def test_regions_where_the_table_puts_them(self):
        b, r = self.pair()
        img, regs, size = factory_image.build_image(b, r)
        self.assertEqual(size, 4 << 20)
        self.assertEqual([(off, len(d)) for off, d, _ in regs], [
            (0x1000, 300), (0x8000, 0xC00), (0x9000, 0x6000), (0xF000, 0x1000),
            (0x10000, 0x200000), (0x310000, 0xC0000), (0x3F0000, 0x2000)])
        self.assertEqual(len(img), 0x3F2000)
        self.assertEqual(img[:0x1000], b"\xff" * 0x1000)
        self.assertEqual(img[0x1000:0x1000 + 300], b"B" * 300)
        with open(os.path.join(b, "partition_table", "partition-table.bin"), "rb") as f:
            self.assertEqual(img[0x8000:0x8C00], f.read())
        self.assertEqual(img[0x9000:0x10000], b"\xff" * 0x7000)
        self.assertEqual(img[0x10000:0x210000], b"A" * 0x200000)
        self.assertEqual(img[0x210000:0x310000], b"\xff" * 0x100000)
        self.assertEqual(img[0x310000:0x3D0000], b"A" * 0xC0000)
        self.assertEqual(img[0x3F0000:], flash_plan.otadata_initial(0x2000))
        # Each image inside its partition, nothing overlapping.
        parts = {e["label"]: e for e in tl.layout.parse(tl.encode(tl.LAYOUT_B))}
        for off, d, what in regs:
            for e in parts.values():
                if off == e["offset"]:
                    self.assertLessEqual(len(d), e["size"], what)
        for (o1, d1, _), (o2, _, _) in zip(regs, regs[1:]):
            self.assertLessEqual(o1 + len(d1), o2)

    def test_refusals(self):
        b, r = self.pair(app_size=0x300001)
        with self.assertRaisesRegex(factory_image.FactoryError, "do not fit"):
            factory_image.build_image(b, r)
        self.tmp.cleanup()
        self.setUp()
        b0 = self.build("b0", "aptx_bridge", rows=tl.FACTORY_AND_OTA0)
        r0 = self.build("r0", "aptx_recovery", rows=tl.FACTORY_AND_OTA0)
        with self.assertRaisesRegex(factory_image.FactoryError, "not layout B"):
            factory_image.build_image(b0, r0)
        bench = self.build("bench", "aptx_bench")
        r = self.build("r", "aptx_recovery")
        with self.assertRaisesRegex(factory_image.FactoryError, "bridge build"):
            factory_image.build_image(bench, r)
        with self.assertRaisesRegex(factory_image.FactoryError, "at most one"):
            factory_image.build_image(self.build("b1", "aptx_bridge"), self.build("b2", "aptx_bridge"))

    def test_check_overlap_and_flash_size(self):
        table = tl.layout.parse(tl.encode(tl.LAYOUT_B))
        regs = [(0x1000, b"x" * 0x8000, "bootloader"), (0x8000, b"t", "table")]
        with self.assertRaisesRegex(factory_image.FactoryError, "overlaps"):
            factory_image.check(regs, 4 << 20, table)
        with self.assertRaisesRegex(factory_image.FactoryError, "past the flash size"):
            factory_image.check([(0x1000, b"b", "bootloader"), (0x3F0000, b"o" * 0x2000, "otadata")], 2 << 20, table)

    def test_pieces_and_command_line(self):
        b, r = self.pair()
        out = os.path.join(self.tmp.name, "factory.bin")
        pieces = os.path.join(self.tmp.name, "pieces")
        err = io.StringIO()
        with contextlib.redirect_stderr(err):
            self.assertEqual(factory_image.main(["x", "-o", out, "--pieces", pieces, b, r]), 0, err.getvalue())
        with open(out, "rb") as f:
            img = f.read()
        names = sorted(os.listdir(pieces))
        # All-blank pieces are skipped; the rest put together give the image back.
        rebuilt = bytearray(b"\xff" * len(img))
        for n in names:
            off = int(n[:-4], 16)
            self.assertEqual(off % factory_image.PIECE, 0)
            with open(os.path.join(pieces, n), "rb") as f:
                d = f.read()
            self.assertLessEqual(len(d), factory_image.PIECE)
            rebuilt[off:off + len(d)] = d
        self.assertEqual(bytes(rebuilt), img)
        self.assertIn("0x000000.bin", names)
        self.assertIn("0x3c0000.bin", names)
        with contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(factory_image.main(["x", b, r]), 2)


if __name__ == "__main__":
    unittest.main()
