"""Tests for tools/static_ram.py on a canned excerpt of a link map: input
sections on one line and on two (a long name alone on its line), the
internal data RAM range, members of other archives, empty sections, and
the exit status of the budget."""

import contextlib
import io
import os
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "..", "tools"))
import static_ram  # noqa: E402

MAP = """\
Linker script and memory map
 .data          0x00000000        0x0 esp-idf/coex_policy/libcoex_policy.a(coex_policy_core.c.obj)
 .bss           0x00000000        0x0 esp-idf/coex_policy/libcoex_policy.a(coex_policy_core.c.obj)
 .dram1.11      0x3ffc0cb0       0x40 esp-idf/coex_policy/libcoex_policy.a(coex_policy_radio.c.obj)
 .bss.s_tcpip   0x3ffc65e8        0x4 esp-idf/coex_policy/libcoex_policy.a(coex_policy.c.obj)
 .bss.s_kept_seq
                0x3ffc65f4       0x24 esp-idf/coex_policy/libcoex_policy.a(coex_policy.c.obj)
 .bss.s_other   0x3ffc7000      0x100 esp-idf/bt_source/libbt_source.a(bt_source.c.obj)
 .rodata.names  0x3f412340       0x80 esp-idf/coex_policy/libcoex_policy.a(coex_policy_show.c.obj)
 .ext_ram.bss.x 0x3f800000      0x200 esp-idf/coex_policy/libcoex_policy.a(coex_policy.c.obj)
 .text.cxp_tick 0x400d1234      0x300 esp-idf/coex_policy/libcoex_policy.a(coex_policy_logic.c.obj)
"""


class StaticRamTest(unittest.TestCase):
    def setUp(self):
        fd, self.path = tempfile.mkstemp(suffix=".map")
        with os.fdopen(fd, "w") as f:
            f.write(MAP)

    def tearDown(self):
        os.unlink(self.path)

    def run_main(self, *args):
        out, err = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            rc = static_ram.main([self.path, "libcoex_policy.a", *args])
        return rc, out.getvalue(), err.getvalue()

    def test_internal_sections_only(self):
        with open(self.path) as f:
            found = static_ram.internal(f, "libcoex_policy.a")
        self.assertEqual(sorted(found), sorted([
            (".dram1.11", 0x40, "coex_policy_radio.c.obj"),
            (".bss.s_tcpip", 4, "coex_policy.c.obj"),
            (".bss.s_kept_seq", 0x24, "coex_policy.c.obj"),
        ]))

    def test_within_budget(self):
        rc, out, _ = self.run_main("--limit", "104", "--list")
        self.assertEqual(rc, 0)
        self.assertIn("104 bytes of static internal RAM (budget 104)", out)
        self.assertIn(".bss.s_kept_seq", out)

    def test_above_budget(self):
        rc, _, err = self.run_main("--limit", "103")
        self.assertEqual(rc, 1)
        self.assertIn("above its budget of 103", err)


if __name__ == "__main__":
    unittest.main()
