#!/usr/bin/env python3
"""Static internal RAM of one archive in a firmware image, from the link map.

    tools/static_ram.py MAP ARCHIVE [--limit BYTES] [--list]

Sums the input sections the linker placed into the ESP32's internal data
RAM (0x3FFAE000 to 0x3FFFFFFF: .data, .bss, .dram1 and the like) that come
from members of ARCHIVE (for example libcoex_policy.a). With --list every
section is printed with its size, largest first. With --limit the script
fails (exit status 1) when the sum exceeds BYTES: the build-time budget of
a component whose working memory belongs in internal RAM and nothing else.

The map is the one the ESP-IDF build writes (<build>/<project>.map). An
input section is a line " <name> <address> <size> <file>"; a long name
stands alone on its line and the rest follows on the next. The script
imports nothing from ESP-IDF.
"""

import argparse
import re
import sys

DRAM_LO = 0x3FFAE000
DRAM_HI = 0x40000000

_ENTRY = re.compile(r"^\s+(\S+)\s+0x([0-9a-fA-F]+)\s+0x([0-9a-fA-F]+)\s+(\S.*)$")
_NAME_ONLY = re.compile(r"^\s+(\.\S+)\s*$")
_REST = re.compile(r"^\s+0x([0-9a-fA-F]+)\s+0x([0-9a-fA-F]+)\s+(\S.*)$")


def sections(lines):
    """Yield (name, address, size, file) of every input section in the map."""
    pending = None
    for line in lines:
        line = line.rstrip("\n")
        if pending is not None:
            m = _REST.match(line)
            if m:
                yield pending, int(m.group(1), 16), int(m.group(2), 16), m.group(3).strip()
                pending = None
                continue
            pending = None
        m = _ENTRY.match(line)
        if m and m.group(1).startswith("."):
            yield m.group(1), int(m.group(2), 16), int(m.group(3), 16), m.group(4).strip()
            continue
        m = _NAME_ONLY.match(line)
        if m:
            pending = m.group(1)


def internal(lines, archive):
    """Sections of ARCHIVE's members in internal data RAM: [(name, size, member)]."""
    out = []
    seen = set()
    for name, addr, size, path in sections(lines):
        if size == 0 or not (DRAM_LO <= addr < DRAM_HI):
            continue
        m = re.search(r"(?:^|/)" + re.escape(archive) + r"\(([^)]*)\)", path)
        if not m:
            continue
        key = (name, addr)
        if key in seen:
            continue
        seen.add(key)
        out.append((name, size, m.group(1)))
    return out


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("map")
    ap.add_argument("archive")
    ap.add_argument("--limit", type=int, default=None)
    ap.add_argument("--list", action="store_true")
    args = ap.parse_args(argv)
    with open(args.map, encoding="utf-8", errors="replace") as f:
        found = internal(f, args.archive)
    total = sum(s for _, s, _ in found)
    if args.list:
        for name, size, member in sorted(found, key=lambda x: (-x[1], x[0])):
            print(f"{size:6d}  {name:32s} {member}")
    limit = f" (budget {args.limit})" if args.limit is not None else ""
    print(f"{args.archive}: {total} bytes of static internal RAM{limit}")
    if args.limit is not None and total > args.limit:
        print(f"error: {args.archive} holds {total} bytes of static internal RAM, above its budget of "
              f"{args.limit}: its state belongs in external RAM, only the hooks' working memory in "
              f"internal RAM", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
