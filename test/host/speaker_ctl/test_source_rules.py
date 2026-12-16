"""Source rules of components/speaker_ctl (see docs/SPEAKER_PROTOCOL.md).

1. Brand, model and vendor-service words appear in components/speaker_ctl,
   main, the page and settings components, the product configuration and
   the general documents only in the driver directory and in the
   component's CMake source list.
2. The transport's send, the driver's frame builder and the write rows'
   encoders are called from exactly one file: spk_link.c, the gate.
3. esp_spp_write appears only in spk_tr_rfcomm.c.

Run with the repository root as the only argument, or from ctest.
"""

import os
import re
import sys
import unittest

ROOT = None

BRAND = re.compile(r"soundcore|motion\+|a3116|a3947|liberty|boom|a3118|a3129|anker|gaia|0cf12d31|0x0c,\s*0xf1,\s*0x2d,\s*0x31", re.IGNORECASE)
SOURCE_EXT = (".c", ".h", ".txt", ".cmake", ".py", ".md", "Kconfig")


def files_under(rel):
    base = os.path.join(ROOT, rel)
    if os.path.isfile(base):
        yield rel
        return
    for dirpath, _dirs, names in os.walk(base):
        for name in names:
            if name.endswith(SOURCE_EXT):
                yield os.path.relpath(os.path.join(dirpath, name), ROOT)


def read(rel):
    with open(os.path.join(ROOT, rel), encoding="utf-8", errors="replace") as f:
        return f.read()


class SourceRules(unittest.TestCase):
    def test_brand_words_only_in_drivers(self):
        bad = []
        scanned = 0
        for top in ("components/speaker_ctl", "main", "components/web_ui", "components/config", "sdkconfig.defaults",
                    "README.md", "docs/DEVELOPMENT.md", "tools/README.md"):
            for rel in files_under(top):
                scanned += 1
                if rel.startswith(os.path.join("components", "speaker_ctl", "drivers") + os.sep):
                    continue
                for n, line in enumerate(read(rel).splitlines(), 1):
                    if not BRAND.search(line):
                        continue
                    # The component's source list names the driver files.
                    if rel == os.path.join("components", "speaker_ctl", "CMakeLists.txt") and \
                            re.fullmatch(r'\s*("drivers/[\w.]+\.c"\s*)+\)?\s*', line):
                        continue
                    bad.append("%s:%d: %s" % (rel, n, line.strip()))
        self.assertGreater(scanned, 10)
        self.assertEqual(bad, [], "brand words outside the driver directory")

    def calls(self, needle):
        hits = {}
        for rel in files_under("components/speaker_ctl"):
            n = read(rel).count(needle)
            if n:
                hits[rel] = n
        return hits

    def test_send_only_in_the_gate(self):
        self.assertEqual(self.calls("->send("), {os.path.join("components", "speaker_ctl", "spk_link.c"): 1})

    def test_build_and_encode_only_in_the_gate(self):
        gate = os.path.join("components", "speaker_ctl", "spk_link.c")
        self.assertEqual(self.calls("->build("), {gate: 1})
        self.assertEqual(self.calls("->encode("), {gate: 1})

    def test_spp_write_only_in_the_transport(self):
        hits = []
        for top in ("components/speaker_ctl", "main"):
            for rel in files_under(top):
                if "esp_spp_write" in read(rel):
                    hits.append(rel)
        self.assertEqual(hits, [os.path.join("components", "speaker_ctl", "spk_tr_rfcomm.c")])


if __name__ == "__main__":
    ROOT = os.path.abspath(sys.argv.pop(1) if len(sys.argv) > 1 else
                           os.path.join(os.path.dirname(__file__), "..", "..", ".."))
    unittest.main(verbosity=2)
