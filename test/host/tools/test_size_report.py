"""Tests for tools/size_report.py: sdkconfig parsing, the slot ceiling, and
the report on build directories made of canned esp_idf_size output."""

import contextlib
import io
import json
import os
import sys
import tempfile
import time
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "..", "tools"))
import size_report  # noqa: E402

# Shape of "esp_idf_size --format json2" (summary) and "--archives" output.
SUMMARY = {
    "version": "1.2",
    "total_size": 1899881,
    "layout": [
        {"name": "Flash Code", "total": 0, "used": 1434300, "free": 0, "parts": {".text": {"size": 1434300}}},
        {"name": "Flash Data", "total": 0, "used": 307692, "free": 0, "parts": {".rodata": {"size": 307420}}},
        {"name": "IRAM", "total": 131072, "used": 125343, "free": 5729, "parts": {".text": {"size": 124315}}},
        {"name": "DRAM", "total": 124580, "used": 63802, "free": 60778, "parts": {".data": {"size": 32506}}},
    ],
}


def archive(flash_text, rodata, data, bss, iram):
    return {
        "abbrev_name": "x",
        "size": flash_text + rodata + data + bss + iram,
        "memory_types": {
            "Flash Code": {"size": flash_text, "sections": {".flash.text": {"size": flash_text}}},
            "Flash Data": {"size": rodata, "sections": {".flash.rodata": {"size": rodata}}},
            "DRAM": {"size": data + bss, "sections": {".dram0.data": {"size": data}, ".dram0.bss": {"size": bss}}},
            "IRAM": {"size": iram, "sections": {".iram0.text": {"size": iram}}},
        },
    }


ARCHIVES = {
    "esp-idf/bt/libbt.a": archive(283065, 18868, 4832, 422, 1646),
    "/idf/components/esp_wifi/lib/esp32/libnet80211.a": archive(100000, 20000, 5000, 9000, 5796),
    "esp-idf/main/libmain.a": archive(9000, 1000, 100, 50000, 0),
}

SDKCONFIG_BASE = """\
#
# Automatically generated file. DO NOT EDIT.
#
CONFIG_IDF_TARGET="esp32"
CONFIG_COMPILER_OPTIMIZATION_PERF=y
# CONFIG_COMPILER_OPTIMIZATION_SIZE is not set
CONFIG_LOG_MAXIMUM_LEVEL=3
"""


def sdkconfig(*on, off=(), base=SDKCONFIG_BASE):
    text = base
    for s in on:
        text += f"{s}=y\n"
    for s in off:
        text += f"# {s} is not set\n"
    return text


def make_build(root, name, image_bytes, cfg_text, summary=SUMMARY, archives=ARCHIVES, overlay=None):
    d = os.path.join(root, name)
    os.makedirs(os.path.join(d, size_report.CACHE_DIR))
    with open(os.path.join(d, "project_description.json"), "w") as f:
        json.dump({"project_name": "aptx_bridge", "app_bin": "aptx_bridge.bin"}, f)
    with open(os.path.join(d, "aptx_bridge.bin"), "wb") as f:
        f.truncate(image_bytes)
    with open(os.path.join(d, "sdkconfig"), "w") as f:
        f.write(cfg_text)
    with open(os.path.join(d, size_report.CACHE_DIR, "summary.json"), "w") as f:
        json.dump(summary, f)
    with open(os.path.join(d, size_report.CACHE_DIR, "archives.json"), "w") as f:
        json.dump(archives, f)
    if overlay is not None:
        with open(os.path.join(d, "overlay-list.txt"), "w") as f:
            f.write(overlay + "\n")
    return d


class SdkconfigTest(unittest.TestCase):
    def test_parse(self):
        with tempfile.TemporaryDirectory() as t:
            p = os.path.join(t, "sdkconfig")
            with open(p, "w") as f:
                f.write(sdkconfig("CONFIG_SPEAKER_CTL", off=("CONFIG_BRIDGE_SETUP_AP",)))
            cfg = size_report.read_sdkconfig(p)
        self.assertEqual(cfg["CONFIG_IDF_TARGET"], "esp32")
        self.assertEqual(cfg["CONFIG_COMPILER_OPTIMIZATION_SIZE"], "n")
        self.assertEqual(cfg["CONFIG_SPEAKER_CTL"], "y")
        self.assertEqual(cfg["CONFIG_BRIDGE_SETUP_AP"], "n")
        self.assertEqual(cfg["CONFIG_LOG_MAXIMUM_LEVEL"], "3")
        self.assertNotIn("CONFIG_CODEC_LDAC", cfg)


class CeilingTest(unittest.TestCase):
    def test_ceiling(self):
        # The application slot of partitions.csv less 256 KB.
        self.assertEqual(size_report.slot_ceiling(), 3_145_728 - 262_144)


class BuildDirTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = self.tmp.name

    def tearDown(self):
        self.tmp.cleanup()

    def test_load(self):
        d = make_build(self.root, "build-wrover", 1_900_000, sdkconfig(), overlay="")
        b = size_report.load_build(d, size_python="/nonexistent")
        self.assertEqual(b["name"], "build-wrover")
        self.assertEqual(b["opt"], "-O2")
        self.assertEqual(b["overlay"], "")
        m = b["metrics"]
        self.assertEqual(m["image bytes"], 1_900_000)
        self.assertEqual(m["flash code"], 1434300)
        self.assertEqual(m["flash data (rodata)"], 307692)
        self.assertEqual(m["IRAM free"], 5729)
        self.assertEqual(m["DRAM free"], 60778)
        # .bss takes no image bytes.
        self.assertEqual(b["archives"]["libbt.a"], 283065 + 18868 + 4832 + 1646)
        self.assertEqual(b["archives"]["libmain.a"], 9000 + 1000 + 100)
        self.assertEqual(b["archives"]["libnet80211.a"], 100000 + 20000 + 5000 + 5796)

    def test_size_optimised(self):
        cfg = sdkconfig("CONFIG_COMPILER_OPTIMIZATION_SIZE",
                        base=SDKCONFIG_BASE.replace("CONFIG_COMPILER_OPTIMIZATION_PERF=y\n", "")
                                           .replace("# CONFIG_COMPILER_OPTIMIZATION_SIZE is not set\n", ""))
        d = make_build(self.root, "build-rev1-wrover", 1_500_000, cfg, overlay="rev1")
        b = size_report.load_build(d, size_python="/nonexistent")
        self.assertEqual(b["opt"], "-Os")
        self.assertEqual(b["overlay"], "rev1")

    def test_no_map_no_cache(self):
        d = make_build(self.root, "b", 10, sdkconfig())
        os.remove(os.path.join(d, size_report.CACHE_DIR, "summary.json"))
        with self.assertRaises(SystemExit):
            size_report.load_build(d, size_python="/nonexistent")

    def test_stale_cache_regenerates(self):
        # A map newer than the cache means the cache is out of date: the size
        # tool is run (here a Python that does not exist, so it fails).
        d = make_build(self.root, "b", 10, sdkconfig())
        cache = os.path.join(d, size_report.CACHE_DIR, "summary.json")
        old = time.time() - 100
        os.utime(cache, (old, old))
        with open(os.path.join(d, "aptx_bridge.map"), "w") as f:
            f.write("map\n")
        with self.assertRaises(SystemExit) as cm:
            size_report.load_build(d, size_python="/nonexistent")
        self.assertIn("esp_idf_size", str(cm.exception))

    def test_report_with_baseline_and_ceiling(self):
        base = make_build(self.root, "build-wrover", 1_900_000, sdkconfig())
        small = dict(ARCHIVES)
        small["esp-idf/bt/libbt.a"] = archive(200000, 10000, 4832, 422, 1646)
        trial = make_build(self.root, "build-small-wrover", 1_600_000, sdkconfig(), archives=small,
                           summary={**SUMMARY, "layout": [
                               {"name": "Flash Code", "used": 1200000},
                               {"name": "Flash Data", "used": 250000},
                               {"name": "IRAM", "free": 6000},
                               {"name": "DRAM", "free": 61000}]})
        big = make_build(self.root, "build-big-wrover", 2_900_000, sdkconfig("CONFIG_SPEAKER_CTL"))
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            rc = size_report.main(["--size-python", "/nonexistent", "--baseline", base, trial, big])
        text = out.getvalue()
        self.assertEqual(rc, 0)
        self.assertIn("1600000 (-300000)", text)       # image bytes against the baseline
        self.assertIn("2900000 (+1000000)", text)
        self.assertIn("1200000 (-234300)", text)       # flash code
        self.assertIn("6000 (+271)", text)             # IRAM free
        libbt = [line for line in text.splitlines() if line.strip().startswith("libbt.a")]
        self.assertEqual(len(libbt), 1)
        self.assertIn("(-91933)", libbt[0])
        # Ceiling lines: one per build (not the baseline); the big one is above.
        self.assertIn("build-small-wrover: image 1600000, ceiling 2883584 (slot 3145728 less 262144), "
                      "margin +1283584", text)
        self.assertIn("build-big-wrover: image 2900000, ceiling 2883584 (slot 3145728 less 262144), "
                      "margin -16416, ABOVE the ceiling", text)
        self.assertNotIn("build-wrover: image", text)
        # --check fails on the build above the ceiling.
        with contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(size_report.main(["--check", "--size-python", "/nonexistent", trial]), 0)
            self.assertEqual(size_report.main(["--check", "--size-python", "/nonexistent", trial, big]), 1)

    def test_archive_limit(self):
        d = make_build(self.root, "b", 10, sdkconfig())
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            size_report.main(["--archives", "1", "--size-python", "/nonexistent", d])
        self.assertIn("libbt.a", out.getvalue())
        self.assertNotIn("libnet80211.a", out.getvalue())


if __name__ == "__main__":
    unittest.main()
