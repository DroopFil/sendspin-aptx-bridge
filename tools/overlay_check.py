#!/usr/bin/env python3
"""Check that every line of the configuration overlays holds in a resolved sdkconfig.

    tools/overlay_check.py <sdkconfig> <kconfig_menus.json> <overlay>...

An overlay line that names a symbol whose dependencies are not met is
dropped by Kconfig without a word, and so is a value that a "select" or a
later default overrides: the build then makes an image without the variant
that was asked for. This script compares each "CONFIG_X=value" and
"# CONFIG_X is not set" line of the overlays (a later overlay wins over an
earlier one, as in the build) with the resolved sdkconfig and lists every
line that does not hold.

A symbol that the project does not know at all (its component is not part
of this project, for example a Bluetooth option in the recovery image) is
skipped: kconfig_menus.json, which ESP-IDF writes next to sdkconfig, lists
every symbol of the project, also those whose dependencies are not met.

Exit status: 0 every line holds, 1 at least one does not, 2 usage or file
error. Plain Python, no ESP-IDF needed.
"""

import json
import re
import sys

LINE_SET = re.compile(r"^(CONFIG_[A-Za-z0-9_]+)=(.*)$")
LINE_UNSET = re.compile(r"^# (CONFIG_[A-Za-z0-9_]+) is not set$")


def read_config(path):
    """{symbol: value} from an sdkconfig or overlay file; "n" for unset."""
    out = {}
    with open(path, encoding="utf-8") as f:
        for line in f:
            line = line.rstrip("\n").strip()
            m = LINE_SET.match(line)
            if m:
                out[m.group(1)] = m.group(2)
                continue
            m = LINE_UNSET.match(line)
            if m:
                out[m.group(1)] = "n"
    return out


def known_symbols(menus_path):
    with open(menus_path, encoding="utf-8") as f:
        menus = json.load(f)
    names = set()
    stack = list(menus)
    while stack:
        node = stack.pop()
        if node.get("name"):
            names.add("CONFIG_" + node["name"])
        stack.extend(node.get("children") or [])
    return names


def same(want, got):
    if want == got:
        return True
    try:
        return int(want, 0) == int(got, 0)
    except ValueError:
        return False


def check(resolved, known, overlays):
    """[(overlay, symbol, wanted, resolved or None)] for every line that does not hold."""
    wanted = {}
    for path in overlays:
        for sym, val in read_config(path).items():
            wanted[sym] = (path, val)
    bad = []
    for sym, (path, val) in sorted(wanted.items()):
        if sym not in known:
            continue
        got = resolved.get(sym)
        if got is None:
            if val == "n":
                continue        # hidden, so off: what the line asks for
            bad.append((path, sym, val, None))
        elif not same(val, got):
            bad.append((path, sym, val, got))
    return bad


def main(argv):
    if len(argv) < 3:
        sys.stderr.write(__doc__.split("\n\n")[1] + "\n")
        return 2
    try:
        resolved = read_config(argv[1])
        known = known_symbols(argv[2])
        bad = check(resolved, known, argv[3:])
    except (OSError, ValueError) as e:
        sys.stderr.write("overlay_check.py: %s\n" % e)
        return 2
    for path, sym, val, got in bad:
        sys.stderr.write("%s: %s=%s does not hold: %s\n" % (
            path, sym, val, "not set (dependencies not met)" if got is None else "resolved to " + got))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
