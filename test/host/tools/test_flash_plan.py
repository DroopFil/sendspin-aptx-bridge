"""Unit tests for tools/flash_plan.py and tools/flash.sh --dry-run.

Build directories are faked: project_description.json, flasher_args.json
(with ESP-IDF's own offsets, which the plan must ignore), a partition table
encoded as in test_layout.py, and image files of chosen sizes. Each case
states which images go where for one mode (tools/README.md, "Flash layout and flashing").

Run: python3 test/host/tools/test_flash_plan.py [-v]
"""

import binascii
import contextlib
import importlib.util
import io
import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, "..", "..", "..")
sys.path.insert(0, HERE)
import test_layout as tl  # noqa: E402

_spec = importlib.util.spec_from_file_location("flash_plan", os.path.join(ROOT, "tools", "flash_plan.py"))
flash_plan = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(flash_plan)


class Fixture(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.stage = os.path.join(self.tmp.name, "stage")
        os.makedirs(self.stage)

    def build(self, name, project, rows=tl.LAYOUT_B, app_size=1000, otadata_file=True, app_offset=None, chip=None):
        d = os.path.join(self.tmp.name, name)
        os.makedirs(os.path.join(d, "partition_table"))
        if chip is not None:
            os.makedirs(os.path.join(d, "config"))
            with open(os.path.join(d, "config", "sdkconfig.json"), "w") as f:
                json.dump({"ESP32_REV_MIN_FULL": chip[0], "SPIRAM_CACHE_WORKAROUND": chip[1]}, f)
        os.makedirs(os.path.join(d, "bootloader"))
        with open(os.path.join(d, "partition_table", "partition-table.bin"), "wb") as f:
            f.write(tl.encode(rows))
        with open(os.path.join(d, "bootloader", "bootloader.bin"), "wb") as f:
            f.write(b"B" * 300)
        with open(os.path.join(d, project + ".bin"), "wb") as f:
            f.write(b"A" * app_size)
        # ESP-IDF's choice: the first application partition.
        if app_offset is None:
            app_offset = [r for r in rows if r[1] == "app"][0][3]
        args = {
            "write_flash_args": ["--flash-mode", "dio", "--flash-size", "4MB", "--flash-freq", "80m"],
            "flash_files": {},
            "bootloader": {"offset": "0x1000", "file": "bootloader/bootloader.bin"},
            "partition-table": {"offset": "0x8000", "file": "partition_table/partition-table.bin"},
            "app": {"offset": hex(app_offset), "file": project + ".bin"},
            "extra_esptool_args": {"after": "hard-reset", "before": "default-reset", "stub": True, "chip": "esp32"},
        }
        if otadata_file and any(r[2] == "ota" for r in rows):
            with open(os.path.join(d, "ota_data_initial.bin"), "wb") as f:
                f.write(b"\xff" * 0x2000)
            args["otadata"] = {"offset": "0x3f0000", "file": "ota_data_initial.bin"}
        with open(os.path.join(d, "flasher_args.json"), "w") as f:
            json.dump(args, f)
        with open(os.path.join(d, "project_description.json"), "w") as f:
            json.dump({"project_name": project, "app_bin": project + ".bin"}, f)
        return d

    def plan(self, paths, mode="default", init=False):
        items, _ = flash_plan.make_plan(paths, mode, init)
        return [(off, "otadata" if isinstance(f, bytes) else os.path.relpath(f, self.tmp.name))
                for off, f, size, what in items]

    def refused(self, paths, mode="default", init=False, msg=""):
        with self.assertRaisesRegex(flash_plan.PlanError, msg):
            flash_plan.make_plan(paths, mode, init)


class LayoutBTest(Fixture):
    def test_bridge_default(self):
        b = self.build("b", "aptx_bridge")
        self.assertEqual(self.plan([b]), [
            (0x1000, "b/bootloader/bootloader.bin"),
            (0x8000, "b/partition_table/partition-table.bin"),
            (0x10000, "b/aptx_bridge.bin"),
        ])

    def test_bridge_and_recovery(self):
        b = self.build("b", "aptx_bridge")
        r = self.build("r", "aptx_recovery")
        expect = [
            (0x1000, "b/bootloader/bootloader.bin"),
            (0x8000, "b/partition_table/partition-table.bin"),
            (0x10000, "b/aptx_bridge.bin"),
            (0x310000, "r/aptx_recovery.bin"),
        ]
        self.assertEqual(self.plan([b, r]), expect)
        self.assertEqual(self.plan([r, b]), expect)

    def test_recovery_alone_is_the_migration(self):
        r = self.build("r", "aptx_recovery")
        self.assertEqual(self.plan([r]), [
            (0x1000, "r/bootloader/bootloader.bin"),
            (0x8000, "r/partition_table/partition-table.bin"),
            (0x310000, "r/aptx_recovery.bin"),
        ])

    def test_app_only(self):
        b = self.build("b", "aptx_bridge")
        self.assertEqual(self.plan([b], "app-only"), [(0x10000, "b/aptx_bridge.bin")])

    def test_app_only_with_init_otadata(self):
        b = self.build("b", "aptx_bridge")
        self.assertEqual(self.plan([b], "app-only", True), [(0x10000, "b/aptx_bridge.bin"), (0x3F0000, "otadata")])

    def test_recovery_only(self):
        r = self.build("r", "aptx_recovery")
        self.assertEqual(self.plan([r], "recovery-only"), [(0x310000, "r/aptx_recovery.bin")])

    def test_benchmark_writes_its_image_only(self):
        bench = self.build("bench", "aptx_bench")
        self.assertEqual(self.plan([bench]), [(0x10000, "bench/aptx_bench.bin")])

    def test_otadata_never_without_option(self):
        b = self.build("b", "aptx_bridge")
        r = self.build("r", "aptx_recovery")
        self.assertNotIn(0x3F0000, [off for off, _ in self.plan([b, r])])
        self.assertIn((0x3F0000, "otadata"), self.plan([b, r], init=True))

    def test_initial_otadata_entries(self):
        b = self.build("b", "aptx_bridge")
        items, _ = flash_plan.make_plan([b], "app-only", True)
        blob = items[-1][1]
        self.assertEqual(len(blob), 0x2000)

        def entry(off):
            seq, label, state, crc = struct.unpack_from("<I20sII", blob, off)
            return seq, label, state, crc

        # ESP-IDF's reference: the CRC of the sequence of a known entry.
        self.assertEqual(flash_plan.otadata_entry(1)[28:], struct.pack("<I", 0x4743989A))
        seq_a, label, state_a, crc_a = entry(0)
        seq_r, _, state_r, crc_r = entry(0x1000)
        self.assertEqual((seq_a, state_a), (3, 2))
        self.assertEqual((seq_r, state_r), (2, 2))
        self.assertEqual(label, b"\xff" * 20)
        # Sequence n selects slot (n - 1) % 2: the highest valid one is the application's.
        self.assertEqual(((seq_a - 1) % 2, (seq_r - 1) % 2), (0, 1))
        self.assertEqual(blob[32:0x1000], b"\xff" * (0x1000 - 32))
        self.assertEqual(blob[0x1020:], b"\xff" * (0x1000 - 32))
        for seq, crc in ((seq_a, crc_a), (seq_r, crc_r)):
            self.assertEqual(crc, binascii.crc32(struct.pack("<I", seq), 0xFFFFFFFF))

    def test_mode_arguments(self):
        b = self.build("b", "aptx_bridge")
        r = self.build("r", "aptx_recovery")
        self.refused([r], "app-only", msg="--app-only")
        self.refused([b, r], "app-only", msg="--app-only")
        self.refused([b], "recovery-only", msg="--recovery-only")
        self.refused([b, self.build("b2", "aptx_bench")], msg="at most one")

    def test_different_tables_refused(self):
        b = self.build("b", "aptx_bridge")
        r = self.build("r", "aptx_recovery", rows=tl.LAYOUT_B[:3] + [("rcv", "app", "ota_1", 0x310000, 0xD0000),
                                                                      tl.LAYOUT_B[4]])
        self.refused([b, r], msg="different partition tables")

    def test_chip_revisions_must_match(self):
        b1 = self.build("b1", "aptx_bridge", chip=(100, True))
        r3 = self.build("r3", "aptx_recovery", chip=(300, False))
        r1 = self.build("r1", "aptx_recovery", chip=(100, True))
        self.refused([b1, r3], msg="different chip revisions")
        self.assertTrue(self.plan([b1, r1]))
        # One build alone, or a build without sdkconfig.json: nothing to compare.
        self.assertTrue(self.plan([r3], "recovery-only"))
        self.assertTrue(self.plan([b1, self.build("r", "aptx_recovery")]))

    def test_too_large_refused(self):
        self.refused([self.build("b", "aptx_bridge", app_size=0x300001)], msg="do not fit")
        self.refused([self.build("r", "aptx_recovery", app_size=0xE0001)], "recovery-only", msg="do not fit")

    def test_missing_build_refused(self):
        self.refused([os.path.join(self.tmp.name, "none")], msg="not a finished")


class OtherLayoutsTest(Fixture):
    def test_old_layout_bridge(self):
        b = self.build("b", "aptx_bridge", rows=tl.OLD)
        self.assertEqual(self.plan([b]), [
            (0x1000, "b/bootloader/bootloader.bin"),
            (0x8000, "b/partition_table/partition-table.bin"),
            (0x10000, "b/aptx_bridge.bin"),
        ])

    def test_old_layout_recovery_refused(self):
        self.refused([self.build("r", "aptx_recovery", rows=tl.OLD)], msg="not layout B")
        self.refused([self.build("r0", "aptx_recovery", rows=tl.FACTORY_AND_OTA0)], msg="not layout B")

    def test_other_layout_bridge_and_blank_otadata(self):
        b = self.build("b", "aptx_bridge", rows=tl.FACTORY_AND_OTA0)
        items, _ = flash_plan.make_plan([b], "app-only", True)
        self.assertEqual([it[0] for it in items], [0x10000, 0x3F0000])
        self.assertEqual(items[1][1], b"\xff" * 0x2000)

    def test_old_layout_init_otadata_refused(self):
        self.refused([self.build("b", "aptx_bridge", rows=tl.OLD)], "app-only", True, msg="no otadata")

    def test_equal_slots_app_in_ota_0(self):
        b = self.build("b", "aptx_bridge", rows=tl.TWO_EQUAL_SLOTS, app_offset=0x10000)
        self.assertEqual(self.plan([b], "app-only"), [(0x10000, "b/aptx_bridge.bin")])
        self.refused([self.build("r", "aptx_recovery", rows=tl.TWO_EQUAL_SLOTS)], msg="not layout B")


class CommandLineTest(Fixture):
    def test_esptool_arguments_and_stage(self):
        b = self.build("b", "aptx_bridge")
        r = self.build("r", "aptx_recovery")
        out, err = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            rc = flash_plan.main(["flash_plan.py", "--init-otadata", "--stage", self.stage, b, r])
        self.assertEqual(rc, 0, err.getvalue())
        args = out.getvalue().split()
        self.assertEqual(args[:7], ["--chip", "esp32", "--before", "default-reset", "--after", "hard-reset",
                                    "write-flash"])
        pairs = args[13:]
        self.assertEqual(pairs, ["0x1000", "0x1000_bootloader.bin", "0x8000", "0x8000_partition-table.bin",
                                 "0x10000", "0x10000_aptx_bridge.bin", "0x310000", "0x310000_aptx_recovery.bin",
                                 "0x3f0000", "0x3f0000_otadata.bin"])
        for name in pairs[1::2]:
            self.assertTrue(os.path.isfile(os.path.join(self.stage, name)), name)
        with open(os.path.join(self.stage, "0x3f0000_otadata.bin"), "rb") as f:
            self.assertEqual(f.read(), flash_plan.otadata_initial(0x2000))
        self.assertIn("aptx_recovery in ota_1", err.getvalue())

    def test_conflicting_options(self):
        b = self.build("b", "aptx_bridge")
        with contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(flash_plan.main(["x", "--app-only", "--recovery-only", "--stage", self.stage, b]), 2)
            self.assertEqual(flash_plan.main(["x", "--app-only", b]), 2)

    @unittest.skipUnless(shutil.which("bash"), "bash not available")
    def test_flash_sh_dry_run(self):
        b = self.build("b", "aptx_bridge")
        r = self.build("r", "aptx_recovery")
        script = os.path.join(ROOT, "tools", "flash.sh")
        p = subprocess.run(["bash", script, "--dry-run", "--recovery-only", r],
                           capture_output=True, text=True, env=dict(os.environ, PORT="COMX"))
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertRegex(p.stdout, r"--port COMX .* write-flash .* 0x310000 0x310000_aptx_recovery.bin\n$")
        self.assertNotIn("0x1000 ", p.stdout)
        p = subprocess.run(["bash", script, "--dry-run", "--app-only", r], capture_output=True, text=True)
        self.assertEqual(p.returncode, 2)
        self.assertIn("--app-only takes exactly one application build", p.stderr)
        p = subprocess.run(["bash", script, "--dry-run", b, r], capture_output=True, text=True)
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertIn("0x10000 0x10000_aptx_bridge.bin 0x310000 0x310000_aptx_recovery.bin", p.stdout)


if __name__ == "__main__":
    unittest.main()
