"""Unit tests for tools/image_desc.py.

Images are crafted here from the layout in ESP-IDF's esp_app_format.h and
esp_app_desc.h, with made-up contents. When the environment variable
OTA_CRAFTED_IMAGES names a directory, the images that test/host/ota's
test_ota_image wrote there are read as well, so the C and the Python reader
are held to the same layout.

Run: python3 test/host/tools/test_image_desc.py [-v]
"""

import contextlib
import hashlib
import importlib.util
import io
import os
import struct
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
SCRIPT = os.path.join(HERE, "..", "..", "..", "tools", "image_desc.py")

_spec = importlib.util.spec_from_file_location("image_desc", SCRIPT)
image_desc = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(image_desc)

CONFIRMS = 0x0001


def build(project="aptx_bridge", version="v1.2.3-test", chip=0, hash_appended=1,
          desc=True, desc_magic=0x43445242, desc_version=1, caps=CONFIRMS,
          desc_offset=None, seg0_extra=1000, more_segments=(2000, 340), seed=1):
    """Return a crafted application image as bytearray."""
    rnd = seed

    def noise(n):
        nonlocal rnd
        out = bytearray(n)
        for i in range(n):
            rnd = (rnd * 1103515245 + 12345) & 0xFFFFFFFF
            out[i] = (rnd >> 16) & 0xFF
        return out

    appdesc = bytearray(256)
    struct.pack_into("<I", appdesc, 0, 0xABCD5432)
    appdesc[16:48] = version.encode()[:32].ljust(32, b"\0")
    appdesc[48:80] = project.encode()[:32].ljust(32, b"\0")
    appdesc[112:144] = b"v0.0-test".ljust(32, b"\0")
    seg0 = appdesc + noise(seg0_extra)
    if desc:
        d = struct.pack("<IHHII", desc_magic, desc_version, caps, 0, 0)
        if desc_offset is None:
            seg0 = appdesc + d + noise(seg0_extra)
        else:
            rel = desc_offset - 32
            seg0[rel:rel + 16] = d
    segs = [(0x3F400020, bytes(seg0))]
    for i, n in enumerate(more_segments):
        segs.append((0x3FFB0000 + 0x1000 * i, bytes(noise(n))))

    img = bytearray(24)
    img[0] = 0xE9
    img[1] = len(segs)
    img[2] = 2
    img[3] = 0x20
    struct.pack_into("<I", img, 4, 0x40080000)
    img[8] = 0xEE
    struct.pack_into("<H", img, 12, chip)
    img[23] = hash_appended
    xsum = 0xEF
    for load, data in segs:
        img += struct.pack("<II", load, len(data)) + data
        for b in data:
            xsum ^= b
    end = (len(img) + 1 + 15) & ~15
    img += bytes(end - len(img))
    img[end - 1] = xsum
    img += hashlib.sha256(bytes(img)).digest()
    return img


def reseal(img):
    """Recompute the appended digest after a deliberate change."""
    img[-32:] = hashlib.sha256(bytes(img[:-32])).digest()
    return img


class ParseTest(unittest.TestCase):

    def test_valid_with_descriptor(self):
        img = build()
        info = image_desc.parse(img)
        self.assertEqual(info["project"], "aptx_bridge")
        self.assertEqual(info["version"], "v1.2.3-test")
        self.assertEqual(info["chip"], "esp32")
        self.assertEqual(info["image_len"], len(img))
        self.assertEqual(info["sha256"], bytes(img[-32:]).hex())
        self.assertEqual(info["desc"], {"offset": 288, "version": 1, "caps": CONFIRMS})
        self.assertIsNone(info["desc_elsewhere"])

    def test_no_descriptor(self):
        info = image_desc.parse(build(desc=False))
        self.assertIsNone(info["desc"])
        self.assertIsNone(info["desc_elsewhere"])

    def test_descriptor_bad_magic_or_version(self):
        self.assertIsNone(image_desc.parse(build(desc_magic=0x43445243))["desc"])
        self.assertIsNone(image_desc.parse(build(desc_version=0))["desc"])

    def test_descriptor_moved(self):
        info = image_desc.parse(build(desc_offset=512))
        self.assertIsNone(info["desc"])
        self.assertEqual(info["desc_elsewhere"], {"offset": 512, "version": 1, "caps": CONFIRMS})

    def test_descriptor_only_inside_first_segment(self):
        # First segment ends with the application description: what lies at
        # offset 288 is the next segment's header.
        img = build(desc=False, seg0_extra=0, more_segments=(16,))
        struct.pack_into("<II", img, 288, 0x43445242, 16)
        reseal(img)
        # The checksum covers only segment data, the header change keeps it.
        info = image_desc.parse(img)
        self.assertIsNone(info["desc"])

    def test_text_fields_without_nul(self):
        info = image_desc.parse(build(version="0123456789abcdef0123456789ABCDEFxyz"))
        self.assertEqual(info["version"], "0123456789abcdef0123456789ABCDEF")

    def test_trailing_data(self):
        img = build()
        info = image_desc.parse(img + b"\xff" * 64)
        self.assertEqual(info["image_len"], len(img))
        self.assertEqual(info["file_len"], len(img) + 64)

    def test_refusals(self):
        img = build()
        cases = {
            "too short": img[:100],
            "truncated": img[:-1],
            "truncated in a segment": img[:2000],
            "wrong magic": bytearray([0xEA]) + img[1:],
            "no segments": img[:1] + b"\0" + img[2:],
            "no hash flag": reseal(build(hash_appended=0)),
        }
        bad_sum = bytearray(img)
        bad_sum[-33] ^= 0x01
        cases["checksum"] = reseal(bad_sum)
        bad_hash = bytearray(img)
        bad_hash[-1] ^= 0x01
        cases["digest"] = bad_hash
        bad_data = bytearray(img)
        bad_data[400] ^= 0x03
        bad_data[404] ^= 0x03
        cases["data changed, checksum kept"] = bad_data
        unaligned = bytearray(img)
        struct.pack_into("<I", unaligned, 28, 256 + 16 + 1000 + 2)
        cases["unaligned segment"] = unaligned
        no_app_desc = bytearray(img)
        no_app_desc[32] ^= 0x01
        cases["no application description"] = reseal(no_app_desc)
        for what, data in cases.items():
            with self.subTest(what=what):
                with self.assertRaises(image_desc.ImageError):
                    image_desc.parse(bytes(data))

    def test_single_bit_flips(self):
        img = build(seg0_extra=40, more_segments=(64, 8))
        for i in range(len(img)):
            for b in range(8):
                img[i] ^= 1 << b
                try:
                    image_desc.parse(bytes(img))
                    ok = True
                except image_desc.ImageError:
                    ok = False
                img[i] ^= 1 << b
                # A flip in the chip id or in the descriptor leaves a valid
                # image only if the digest still matches, which it does not.
                self.assertFalse(ok, "flip at %d bit %d accepted" % (i, b))

    def test_caps_text(self):
        self.assertEqual(image_desc.caps_text(1), "0x0001 (confirms)")
        self.assertEqual(image_desc.caps_text(0), "0x0000 (none)")
        self.assertEqual(image_desc.caps_text(0x0101), "0x0101 (confirms, 0x0100)")


class CliTest(unittest.TestCase):

    def run_cli(self, data, *args):
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "app.bin")
            with open(path, "wb") as f:
                f.write(data)
            out, err = io.StringIO(), io.StringIO()
            with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
                try:
                    rc = image_desc.main([*args, path])
                except SystemExit as e:   # argparse errors
                    rc = e.code
        return rc, out.getvalue(), err.getvalue()

    def test_descriptor_present(self):
        rc, out, _ = self.run_cli(build())
        self.assertEqual(rc, 0)
        self.assertIn("project:      aptx_bridge", out)
        self.assertIn("version:      v1.2.3-test", out)
        self.assertIn("descriptor:   version 1 at offset 288", out)
        self.assertIn("capabilities: 0x0001 (confirms)", out)

    def test_descriptor_missing_fails(self):
        rc, out, err = self.run_cli(build(desc=False))
        self.assertEqual(rc, 1)
        self.assertIn("none (built without update support)", out)
        self.assertIn("no project descriptor", err)

    def test_descriptor_missing_allowed(self):
        rc, _, _ = self.run_cli(build(desc=False), "--allow-missing")
        self.assertEqual(rc, 0)
        rc, _, _ = self.run_cli(build(desc=False), "--allow-missing", "--require-caps", "confirms")
        self.assertEqual(rc, 1)

    def test_descriptor_moved_fails(self):
        rc, out, err = self.run_cli(build(desc_offset=1024), "--allow-missing")
        self.assertEqual(rc, 1)
        self.assertIn("at offset 1024, expected 288", out)

    def test_require_caps(self):
        rc, _, _ = self.run_cli(build(), "--require-caps", "confirms")
        self.assertEqual(rc, 0)
        rc, _, err = self.run_cli(build(caps=0), "--require-caps", "confirms")
        self.assertEqual(rc, 1)
        self.assertIn("capabilities missing: 0x0001 (confirms)", err)
        rc, _, _ = self.run_cli(build(caps=0))
        self.assertEqual(rc, 0)
        rc, _, _ = self.run_cli(build(), "--require-caps", "bogus")
        self.assertEqual(rc, 2)

    def test_project(self):
        rc, _, _ = self.run_cli(build(), "--project", "aptx_bridge")
        self.assertEqual(rc, 0)
        rc, _, err = self.run_cli(build(project="other"), "--project", "aptx_bridge")
        self.assertEqual(rc, 2)
        self.assertIn("expected 'aptx_bridge'", err)

    def test_invalid_image(self):
        img = build()
        img[-1] ^= 1
        rc, out, err = self.run_cli(img)
        self.assertEqual(rc, 2)
        self.assertEqual(out, "")
        self.assertIn("SHA-256", err)

    def test_missing_file(self):
        out, err = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            rc = image_desc.main(["/nonexistent/app.bin"])
        self.assertEqual(rc, 2)


@unittest.skipUnless(os.environ.get("OTA_CRAFTED_IMAGES"),
                     "OTA_CRAFTED_IMAGES not set (images written by test_ota_image)")
class CrossCheckTest(unittest.TestCase):
    """Images the C test wrote: both readers must agree on them."""

    def read(self, name):
        with open(os.path.join(os.environ["OTA_CRAFTED_IMAGES"], name), "rb") as f:
            return f.read()

    def test_confirms(self):
        info = image_desc.parse(self.read("confirms.bin"))
        self.assertEqual(info["project"], "aptx_bridge")
        self.assertEqual(info["desc"], {"offset": 288, "version": 1, "caps": CONFIRMS})

    def test_no_confirm(self):
        info = image_desc.parse(self.read("no_confirm.bin"))
        self.assertEqual(info["desc"], {"offset": 288, "version": 1, "caps": 0})

    def test_no_desc(self):
        info = image_desc.parse(self.read("no_desc.bin"))
        self.assertIsNone(info["desc"])
        self.assertIsNone(info["desc_elsewhere"])

    def test_bad_hash(self):
        with self.assertRaises(image_desc.ImageError):
            image_desc.parse(self.read("bad_hash.bin"))


if __name__ == "__main__":
    unittest.main()
