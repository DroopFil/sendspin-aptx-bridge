"""Tests for tools/overlay_check.py: overlay lines against a resolved
sdkconfig, with the project's symbol list from kconfig_menus.json."""

import json
import os
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "..", "tools"))
import overlay_check  # noqa: E402

RESOLVED = """\
CONFIG_FEATURE=y
# CONFIG_OFF is not set
CONFIG_PORT=2323
CONFIG_NAME="abc"
CONFIG_ADDR=0x1000
# CONFIG_SELECTED_OFF is not set
"""

# Nested the way ESP-IDF writes the menus; HIDDEN depends on something
# that is off, so the resolved sdkconfig does not list it.
MENUS = [
    {"name": None, "children": [
        {"name": "FEATURE", "children": []},
        {"name": "OFF", "children": []},
        {"name": "PORT", "children": [{"name": "HIDDEN", "children": []}]},
    ]},
    {"name": "NAME", "children": []},
    {"name": "ADDR", "children": []},
    {"name": "SELECTED_OFF", "children": []},
]


class OverlayCheckTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.sdkconfig = self.write("sdkconfig", RESOLVED)
        self.menus = os.path.join(self.tmp.name, "kconfig_menus.json")
        with open(self.menus, "w") as f:
            json.dump(MENUS, f)

    def tearDown(self):
        self.tmp.cleanup()

    def write(self, name, text):
        p = os.path.join(self.tmp.name, name)
        with open(p, "w") as f:
            f.write(text)
        return p

    def run_check(self, *texts):
        overlays = [self.write("overlay%d" % i, t) for i, t in enumerate(texts)]
        return overlay_check.check(overlay_check.read_config(self.sdkconfig),
                                   overlay_check.known_symbols(self.menus), overlays)

    def test_lines_that_hold(self):
        bad = self.run_check("# comment\nCONFIG_FEATURE=y\nCONFIG_OFF=n\n# CONFIG_SELECTED_OFF is not set\n"
                             "CONFIG_PORT=2323\nCONFIG_NAME=\"abc\"\nCONFIG_ADDR=0x01000\nCONFIG_HIDDEN=n\n")
        self.assertEqual(bad, [])

    def test_value_overridden(self):
        bad = self.run_check("CONFIG_OFF=y\nCONFIG_PORT=12\n")
        self.assertEqual([(b[1], b[2], b[3]) for b in bad], [("CONFIG_OFF", "y", "n"), ("CONFIG_PORT", "12", "2323")])

    def test_dependencies_not_met(self):
        bad = self.run_check("CONFIG_HIDDEN=y\n")
        self.assertEqual([(b[1], b[3]) for b in bad], [("CONFIG_HIDDEN", None)])

    def test_unknown_symbol_skipped(self):
        # A component outside this project (an application option in recovery).
        self.assertEqual(self.run_check("CONFIG_NOT_IN_PROJECT=y\n"), [])

    def test_later_overlay_wins(self):
        self.assertEqual(self.run_check("CONFIG_OFF=y\n", "CONFIG_OFF=n\n"), [])
        self.assertEqual(len(self.run_check("CONFIG_OFF=n\n", "CONFIG_OFF=y\n")), 1)

    def test_exit_status(self):
        good = self.write("good", "CONFIG_FEATURE=y\n")
        bad = self.write("bad", "CONFIG_HIDDEN=y\n")
        self.assertEqual(overlay_check.main(["x", self.sdkconfig, self.menus, good]), 0)
        with open(os.devnull, "w") as null:
            old, sys.stderr = sys.stderr, null
            try:
                self.assertEqual(overlay_check.main(["x", self.sdkconfig, self.menus, good, bad]), 1)
                self.assertEqual(overlay_check.main(["x", self.sdkconfig]), 2)
            finally:
                sys.stderr = old


if __name__ == "__main__":
    unittest.main()
