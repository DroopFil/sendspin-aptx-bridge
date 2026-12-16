"""tools.fragment_check: tools/fragment_check.py on a canned link map and fragments."""

import os
import subprocess
import sys
import tempfile
import unittest

TOOLS = os.path.join(os.path.dirname(__file__), "..", "..", "..", "tools")
sys.path.insert(0, TOOLS)
import fragment_check  # noqa: E402

MAP = """Archive member included to satisfy reference by file (symbol)

esp-idf/audio_pipe/libaudio_pipe.a(audio_pipe.c.obj)
                              esp-idf/main/libmain.a(app.c.obj) (audio_pipe_create)
esp-idf/fastaead/libfastaead.a(fa_aead.c.obj)
                              esp-idf/main/libmain.a(app.c.obj) (fa_aead_decrypt_st)

Discarded input sections

 .text          0x00000000        0x0 esp-idf/audio_pipe/libaudio_pipe.a(audio_pipe.c.obj)
 .literal.audio_pipe_unused
                0x00000000        0x8 esp-idf/audio_pipe/libaudio_pipe.a(audio_pipe.c.obj)

Linker script and memory map

 .text.ring_put
                0x40081000       0x40 esp-idf/audio_pipe/libaudio_pipe.a(audio_pipe.c.obj)
 .literal.ring_put
                0x40080f00        0x8 esp-idf/audio_pipe/libaudio_pipe.a(audio_pipe.c.obj)
 .text.aead_data
                0x400d2000      0x120 esp-idf/fastaead/libfastaead.a(fa_aead.c.obj)
 .text.lpc      0x400d3000       0x20 /opt/lib/libbtdm_app.a(arch_main.o)
"""

SDKCONFIG = """CONFIG_FAST=y
# CONFIG_SLOW is not set
CONFIG_NAME="x"
"""

GOOD = """# placed by section
[sections:hot_0]
entries:
    .text.ring_put
    .literal.ring_put

[scheme:hot_0]
entries:
    hot_0 -> iram0_text

[mapping:hot_0]
archive: libaudio_pipe.a
entries:
    audio_pipe (hot_0)

[mapping:fa]
archive: libfastaead.a
entries:
    if FAST = y:
        fa_aead:aead_data (noflash)
    else:
        fa_aead:not_there (noflash)
    if SLOW = y:
        fa_gone (noflash)

[mapping:bt]
archive: libbtdm_app.a
entries:
    arch_main (noflash)
    * (default)
"""


def run(fragments, absent=(), sdkconfig=SDKCONFIG, link=MAP):
    frags = fragment_check.Fragments()
    cfg = fragment_check.read_sdkconfig(sdkconfig.splitlines())
    for i, text in enumerate(fragments):
        frags.parse(f"f{i}.lf", text, cfg)
    return fragment_check.check(fragment_check.LinkMap(link.splitlines()), frags, absent)


class FragmentCheckTest(unittest.TestCase):
    def test_all_match(self):
        self.assertEqual(run([GOOD]), [])

    def test_condition_else_branch(self):
        p = run([GOOD], sdkconfig="CONFIG_SLOW=y\n")
        self.assertTrue(any("fa_aead:not_there" in x and "no input section" in x for x in p), p)
        self.assertTrue(any("fa_gone" in x and "no such object" in x for x in p), p)

    def test_moved_function(self):
        bad = GOOD.replace("fa_aead:aead_data", "fa_aead:aead_dat")
        p = run([bad])
        self.assertTrue(any("aead_dat" in x for x in p), p)

    def test_renamed_object(self):
        bad = GOOD.replace("    audio_pipe (hot_0)", "    audio_pipe_core (hot_0)")
        p = run([bad])
        self.assertTrue(any("audio_pipe_core" in x and "no such object" in x for x in p), p)

    def test_unknown_archive(self):
        bad = GOOD.replace("archive: libbtdm_app.a", "archive: libbtdm.a")
        p = run([bad])
        self.assertTrue(any("libbtdm.a" in x and "archive not in the link" in x for x in p), p)

    def test_inlined_section(self):
        # ring_put inlined into its caller: neither of its sections exists any more
        link = MAP.replace(".text.ring_put", ".text.ring_put2").replace(".literal.ring_put", ".literal.ring_put2")
        p = run([GOOD], link=link)
        self.assertTrue(any("scheme hot_0" in x and ".text.ring_put" in x for x in p), p)
        self.assertTrue(any("none of the sections of scheme hot_0" in x for x in p), p)

    def test_literal_alone_is_enough(self):
        link = MAP.replace(" .text.ring_put\n                0x40081000       0x40 "
                           "esp-idf/audio_pipe/libaudio_pipe.a(audio_pipe.c.obj)\n", "")
        self.assertEqual(run([GOOD], link=link), [])

    def test_absent_pattern(self):
        bad = GOOD.replace("    audio_pipe (hot_0)", "    audio_pipe_xtensa (hot_0)")
        self.assertEqual(run([bad], absent=["libaudio_pipe.a:audio_pipe_x*"]), [])

    def test_syntax_not_understood(self):
        p = run([GOOD.replace("if FAST = y:", "if FAST = y && SLOW = n:")])
        self.assertTrue(any("not understood" in x for x in p), p)

    def test_exit_status_and_list(self):
        with tempfile.TemporaryDirectory() as d:
            paths = {}
            for name, text in (("map", MAP), ("sdkconfig", SDKCONFIG)):
                paths[name] = os.path.join(d, name)
                with open(paths[name], "w") as f:
                    f.write(text)
            mine = os.path.join(d, "repo", "components", "x")
            os.makedirs(mine)
            good = os.path.join(mine, "good.lf")
            with open(good, "w") as f:
                f.write(GOOD)
            other = os.path.join(d, "idf", "bad.lf")
            os.makedirs(os.path.dirname(other))
            with open(other, "w") as f:
                f.write(GOOD.replace("fa_aead:aead_data", "fa_aead:nothing"))
            lst = os.path.join(d, "ldgen_fragments")
            with open(lst, "w") as f:
                f.write(other + "\n" + good + "\n")
            script = os.path.join(TOOLS, "fragment_check.py")
            base = [sys.executable, script, "--map", paths["map"], "--sdkconfig", paths["sdkconfig"]]
            ok = subprocess.run(base + ["--fragments-list", lst, "--under", os.path.join(d, "repo", "components")],
                                capture_output=True, text=True)
            self.assertEqual(ok.returncode, 0, ok.stderr)
            bad = subprocess.run(base + [other], capture_output=True, text=True)
            self.assertEqual(bad.returncode, 1)
            self.assertIn("fa_aead:nothing", bad.stderr)


if __name__ == "__main__":
    unittest.main()
