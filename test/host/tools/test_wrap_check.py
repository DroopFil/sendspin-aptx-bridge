"""tools.wrap_check: tools/wrap_check.py on canned disassembly."""

import os
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "..", "..", "tools"))
import wrap_check  # noqa: E402

HEAD = """
400ece38 <__wrap_restore_lpc_32bit_asm>:
400ece94:	915b81        	l32r	a8, 400d1400 <_stext+0x13e0> (401d192c <restore_lpc_32bit_asm>)
400ece97:	0008e0        	callx8	a8
400ece9a:	f01d          	retw.n

401d1900 <_ZN10micro_flac11decode_lpcEv>:
"""
CALLER_WRAPPED = """401d191a:	078881        	l32r	a8, 4019373c <bta_av_security_cfm+0x1b84> (400ece38 <__wrap_restore_lpc_32bit_asm>)
401d191d:	0008e0        	callx8	a8
"""
CALLER_DIRECT = """401d191a:	0a1234        	call8	401d192c <restore_lpc_32bit_asm>
"""
TAIL = """
401d192c <restore_lpc_32bit_asm>:
401d1930:	fff791        	j	401d1940 <restore_lpc_32bit_asm+0x14>
401d1940:	f01d          	retw.n

401d3639 <_ZN10micro_flac14calculate_crc8EPKhj>:
401d3639:	fe29a1        	l32r	a10, 401d2ee0 <restore_lpc_32bit_asm+0x15b4> (3f4527bc <_ZN10micro_flacL10CRC8_TABLEE>)
"""
SYM = ["restore_lpc_32bit_asm"]


class WrapCheckTest(unittest.TestCase):
    def test_through_wrapper(self):
        self.assertEqual(wrap_check.check((HEAD + CALLER_WRAPPED + TAIL).splitlines(), SYM), [])

    def test_literal_place_is_not_a_use(self):
        # the CRC table's literal sits in the asm function's range: not a reference to it
        p = wrap_check.check((HEAD + CALLER_WRAPPED + TAIL).splitlines(), SYM)
        self.assertFalse(any("calculate_crc8" in x for x in p))

    def test_direct_call_bypasses(self):
        p = wrap_check.check((HEAD + CALLER_DIRECT + TAIL).splitlines(), SYM)
        self.assertTrue(any("decode_lpc" in x and "bypassing" in x for x in p), p)
        self.assertTrue(any("not referenced" in x for x in p), p)

    def test_no_wrapper(self):
        text = "401d1900 <f>:\n" + CALLER_DIRECT + TAIL
        p = wrap_check.check(text.splitlines(), SYM)
        self.assertTrue(any("no such function" in x for x in p), p)

    def test_exit_status(self):
        import tempfile
        with tempfile.NamedTemporaryFile("w", suffix=".dis", delete=False) as f:
            f.write(HEAD + CALLER_DIRECT + TAIL)
            bad = f.name
        with tempfile.NamedTemporaryFile("w", suffix=".dis", delete=False) as f:
            f.write(HEAD + CALLER_WRAPPED + TAIL)
            good = f.name
        try:
            self.assertEqual(wrap_check.main(["--disassembly", bad] + SYM), 1)
            self.assertEqual(wrap_check.main(["--disassembly", good] + SYM), 0)
        finally:
            os.unlink(bad)
            os.unlink(good)


if __name__ == "__main__":
    unittest.main()
