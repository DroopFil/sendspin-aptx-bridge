"""Unit tests for tools/layout.py.

Tables are encoded here from the binary format of ESP-IDF's
gen_esp32part.py (32-octet entries, MD5 entry, 0xFF padding), for the
single-factory layout, the update layout B and two tables that are
neither (two equal OTA slots; a factory partition next to one OTA slot).
One test also checks that the repository's partitions.csv is layout B.

Run: python3 test/host/tools/test_layout.py [-v]
"""

import contextlib
import hashlib
import importlib.util
import io
import json
import os
import struct
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, "..", "..", "..")
SCRIPT = os.path.join(ROOT, "tools", "layout.py")

_spec = importlib.util.spec_from_file_location("layout", SCRIPT)
layout = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(layout)

TYPES = {"app": 0x00, "data": 0x01}
SUBTYPES = {
    ("app", "factory"): 0x00, ("app", "ota_0"): 0x10, ("app", "ota_1"): 0x11,
    ("data", "ota"): 0x00, ("data", "phy"): 0x01, ("data", "nvs"): 0x02, ("data", "coredump"): 0x03,
}

# (label, type, subtype, offset, size)
OLD = [
    ("nvs", "data", "nvs", 0x9000, 0x6000),
    ("phy_init", "data", "phy", 0xF000, 0x1000),
    ("factory", "app", "factory", 0x10000, 0x300000),
]
TWO_EQUAL_SLOTS = [
    ("nvs", "data", "nvs", 0x9000, 0x6000),
    ("phy_init", "data", "phy", 0xF000, 0x1000),
    ("ota_0", "app", "ota_0", 0x10000, 0x1F0000),
    ("ota_1", "app", "ota_1", 0x200000, 0x1F0000),
    ("otadata", "data", "ota", 0x3F0000, 0x2000),
]
LAYOUT_B = [
    ("nvs", "data", "nvs", 0x9000, 0x6000),
    ("phy_init", "data", "phy", 0xF000, 0x1000),
    ("app", "app", "ota_0", 0x10000, 0x300000),
    ("rcv", "app", "ota_1", 0x310000, 0xE0000),
    ("otadata", "data", "ota", 0x3F0000, 0x2000),
]
FACTORY_AND_OTA0 = [
    ("nvs", "data", "nvs", 0x9000, 0x6000),
    ("phy_init", "data", "phy", 0xF000, 0x1000),
    ("app", "app", "ota_0", 0x10000, 0x300000),
    ("factory", "app", "factory", 0x310000, 0xE0000),
    ("otadata", "data", "ota", 0x3F0000, 0x2000),
]


def encode(rows, md5=True, flags=0):
    out = b""
    for label, t, s, off, size in rows:
        out += struct.pack("<2sBBLL16sL", b"\xaa\x50", TYPES[t], SUBTYPES[(t, s)], off, size,
                           label.encode(), flags)
    if md5:
        out += b"\xeb\xeb" + b"\xff" * 14 + hashlib.md5(out).digest()
    return out + b"\xff" * (0xC00 - len(out))


def run(*argv):
    out, err = io.StringIO(), io.StringIO()
    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
        rc = layout.main(["layout.py"] + list(argv))
    return rc, out.getvalue(), err.getvalue()


class ParseTest(unittest.TestCase):
    def check_rows(self, rows):
        entries = layout.parse(encode(rows))
        self.assertEqual([(e["label"], e["type"], e["subtype"], e["offset"], e["size"]) for e in entries], rows)

    def test_old_layout(self):
        self.check_rows(OLD)
        self.assertEqual(layout.layout(layout.parse(encode(OLD))), "factory")

    def test_two_equal_slots(self):
        self.check_rows(TWO_EQUAL_SLOTS)
        self.assertEqual(layout.layout(layout.parse(encode(TWO_EQUAL_SLOTS))), "other")

    def test_layout_b(self):
        self.check_rows(LAYOUT_B)
        self.assertEqual(layout.layout(layout.parse(encode(LAYOUT_B))), "B")

    def test_factory_and_one_slot(self):
        self.check_rows(FACTORY_AND_OTA0)
        self.assertEqual(layout.layout(layout.parse(encode(FACTORY_AND_OTA0))), "other")

    def test_other_layouts(self):
        # Two OTA slots next to a factory partition, B without otadata, and
        # a second slot larger than the application's.
        three = TWO_EQUAL_SLOTS[:4] + [("factory", "app", "factory", 0x3F2000, 0x10000), TWO_EQUAL_SLOTS[4]]
        self.assertEqual(layout.layout(layout.parse(encode(three))), "other")
        self.assertEqual(layout.layout(layout.parse(encode(LAYOUT_B[:4]))), "other")
        self.assertEqual(layout.layout(layout.parse(encode(FACTORY_AND_OTA0[:4]))), "other")
        bigger = [r if r[2] != "ota_1" else ("rcv", "app", "ota_1", 0x110000, 0x2E0000) for r in LAYOUT_B]
        bigger[2] = ("app", "app", "ota_0", 0x10000, 0x100000)
        self.assertEqual(layout.layout(layout.parse(encode(bigger))), "other")

    def test_without_md5(self):
        entries = layout.parse(encode(LAYOUT_B, md5=False))
        self.assertEqual(len(entries), 5)

    def test_flags_kept(self):
        entries = layout.parse(encode(OLD, flags=1))
        self.assertEqual([e["flags"] for e in entries], [1, 1, 1])

    def test_md5_mismatch(self):
        blob = bytearray(encode(LAYOUT_B))
        blob[2 * 32 + 4] ^= 0x01     # offset of the third entry
        with self.assertRaisesRegex(layout.TableError, "MD5"):
            layout.parse(bytes(blob))

    def test_bad_magic(self):
        blob = bytearray(encode(LAYOUT_B))
        blob[32] = 0x00
        with self.assertRaisesRegex(layout.TableError, "magic"):
            layout.parse(bytes(blob))

    def test_empty_table(self):
        with self.assertRaisesRegex(layout.TableError, "empty"):
            layout.parse(b"\xff" * 0xC00)

    def test_no_end_marker(self):
        # 96 entries fill the 3 KB table area; there is no room for a marker.
        blob = b"".join(struct.pack("<2sBBLL16sL", b"\xaa\x50", 1, 2, 0x9000, 0x1000, b"x", 0)
                        for _ in range(0xC00 // 32))
        with self.assertRaisesRegex(layout.TableError, "end marker"):
            layout.parse(blob)

    def test_find_first_of_subtype(self):
        entries = layout.parse(encode(LAYOUT_B))
        self.assertEqual(layout.find(entries, "ota_0")["offset"], 0x10000)
        self.assertEqual(layout.find(entries, "ota_1")["offset"], 0x310000)
        self.assertEqual(layout.find(entries, "ota")["offset"], 0x3F0000)
        self.assertEqual(layout.find(entries, "otadata")["offset"], 0x3F0000)
        self.assertIsNone(layout.find(entries, "factory"))
        self.assertIsNone(layout.find(entries, "coredump"))
        with self.assertRaises(layout.TableError):
            layout.find(entries, "nonsense")


class CommandLineTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)

    def table(self, rows, as_build_dir=False):
        if as_build_dir:
            d = os.path.join(self.tmp.name, "build")
            os.makedirs(os.path.join(d, "partition_table"), exist_ok=True)
            p = os.path.join(d, "partition_table", "partition-table.bin")
        else:
            d = p = os.path.join(self.tmp.name, "t.bin")
        with open(p, "wb") as f:
            f.write(encode(rows))
        return d

    def test_offsets_and_sizes_layout_b(self):
        t = self.table(LAYOUT_B, as_build_dir=True)
        self.assertEqual(run(t, "offset", "ota_0")[:2], (0, "0x10000\n"))
        self.assertEqual(run(t, "size", "ota_0")[:2], (0, "0x300000\n"))
        self.assertEqual(run(t, "offset", "ota_1")[:2], (0, "0x310000\n"))
        self.assertEqual(run(t, "size", "ota_1")[:2], (0, "0xe0000\n"))
        self.assertEqual(run(t, "offset", "factory")[:2], (1, ""))
        self.assertEqual(run(t, "offset", "ota")[:2], (0, "0x3f0000\n"))
        self.assertEqual(run(t, "size", "otadata")[:2], (0, "0x2000\n"))
        self.assertEqual(run(t, "offset", "nvs")[:2], (0, "0x9000\n"))
        self.assertEqual(run(t, "layout")[:2], (0, "B\n"))

    def test_old_layout(self):
        t = self.table(OLD)
        self.assertEqual(run(t, "offset", "factory")[:2], (0, "0x10000\n"))
        self.assertEqual(run(t, "offset", "ota_0")[:2], (1, ""))
        self.assertEqual(run(t, "offset", "ota")[:2], (1, ""))
        self.assertEqual(run(t, "layout")[:2], (0, "factory\n"))

    def test_two_equal_slots(self):
        t = self.table(TWO_EQUAL_SLOTS)
        self.assertEqual(run(t, "offset", "ota_1")[:2], (0, "0x200000\n"))
        self.assertEqual(run(t, "size", "ota_1")[:2], (0, "0x1f0000\n"))
        self.assertEqual(run(t, "offset", "factory")[:2], (1, ""))

    def test_json(self):
        rc, out, _ = run(self.table(LAYOUT_B), "json")
        self.assertEqual(rc, 0)
        j = json.loads(out)
        self.assertEqual(j["layout"], "B")
        self.assertEqual([p["label"] for p in j["partitions"]], ["nvs", "phy_init", "app", "rcv", "otadata"])
        self.assertEqual(j["partitions"][3]["subtype"], "ota_1")

    def test_errors(self):
        t = self.table(LAYOUT_B)
        self.assertEqual(run(t, "offset", "nonsense")[0], 2)
        self.assertEqual(run(t, "offset")[0], 2)
        self.assertEqual(run(t, "json", "x")[0], 2)
        self.assertEqual(run(t, "where", "ota_0")[0], 2)
        self.assertEqual(run(os.path.join(self.tmp.name, "missing"), "layout")[0], 2)


class RepositoryTableTest(unittest.TestCase):
    """partitions.csv of the repository is layout B, and nvs kept its place."""

    def test_partitions_csv_is_layout_b(self):
        rows = []
        with open(os.path.join(ROOT, "partitions.csv")) as f:
            for line in f:
                line = line.split("#", 1)[0].strip()
                if not line:
                    continue
                label, t, s, off, size = [c.strip() for c in line.split(",")[:5]]
                rows.append((label, t, s, int(off, 0), int(size, 0)))
        self.assertEqual(rows, LAYOUT_B)


if __name__ == "__main__":
    unittest.main()
