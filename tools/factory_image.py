#!/usr/bin/env python3
"""Build one flash image for a new module, to be written at offset 0x0.

    tools/factory_image.py -o <out.bin> [--pieces DIR] <app-build-dir> <recovery-build-dir>

The image holds, each where the partition table of the builds puts it:

    0x000000  0xFF up to the bootloader
    0x001000  bootloader (from the application build)
    0x008000  partition table (layout B; both builds must carry the same one)
    0x009000  nvs and phy_init: blank (0xFF), so the module starts with
              default settings and no Wi-Fi credentials
    0x010000  the application in ota_0
    0x310000  the recovery image in ota_1
    0x3F0000  otadata with both entries (tools/flash_plan.py: the
              application active, recovery behind it, both VALID)

The file ends with otadata; the rest of the flash is not written. Every
region is checked against the table: each image inside its partition, no
two regions overlapping, nothing past the flash size of the build.

Writing it erases the settings area: for a new module only, never for a
module that is already set up (that one is migrated or updated with
tools/flash.sh or tools/ota.sh).

--pieces DIR additionally writes the image cut into 256 KB pieces named
<offset>.bin, for writers that take one piece per call. Pieces that are all
0xFF are skipped: they lie in the unused end of the application slot, so
what a module held there before does not matter. The first piece covers
the bootloader, the table and the blank settings area.

Plain Python, no ESP-IDF needed.
"""

import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import flash_plan  # noqa: E402
import layout  # noqa: E402

PIECE = 256 * 1024
FLASH_SIZES = {"1MB": 1 << 20, "2MB": 2 << 20, "4MB": 4 << 20, "8MB": 8 << 20, "16MB": 16 << 20}


class FactoryError(Exception):
    pass


def flash_size(build):
    args = build.args.get("write_flash_args", [])
    for i, a in enumerate(args[:-1]):
        if a == "--flash-size":
            if args[i + 1] not in FLASH_SIZES:
                raise FactoryError("%s: flash size %s not supported here" % (build.path, args[i + 1]))
            return FLASH_SIZES[args[i + 1]]
    raise FactoryError("%s: flasher_args.json names no flash size" % build.path)


def regions(app_dir, rcv_dir):
    """[(offset, bytes, what)] in offset order, and the flash size."""
    try:
        items, settings = flash_plan.make_plan([app_dir, rcv_dir], "default", True)
    except flash_plan.PlanError as e:
        raise FactoryError(str(e))
    builds = [flash_plan.Build(p) for p in (app_dir, rcv_dir)]
    apps = [b for b in builds if not b.recovery]
    if len(apps) != 1 or apps[0].project != "aptx_bridge":
        raise FactoryError("needs one bridge build (aptx_bridge) and one recovery build (aptx_recovery)")
    table = apps[0].table
    if layout.layout(table) != "B":
        raise FactoryError("the partition table is not layout B")
    out = []
    for off, src, size, what in items:
        data = src if isinstance(src, bytes) else open(src, "rb").read()
        out.append((off, data, what))
    # The settings area, blank, so that a module that held something else
    # starts with defaults.
    for name in ("nvs", "phy"):
        e = layout.find(table, name)
        if e is not None:
            out.append((e["offset"], b"\xff" * e["size"], "%s (blank)" % e["label"]))
    out.sort(key=lambda r: r[0])
    return out, flash_size(settings), table


def check(regs, size, table):
    """Every region inside the flash, inside its partition when it is one,
    and no two regions overlapping."""
    if regs[0][0] < 0x1000:
        raise FactoryError("%s at 0x%x: below the bootloader" % (regs[0][2], regs[0][0]))
    for (o1, d1, w1), (o2, d2, w2) in zip(regs, regs[1:]):
        if o1 + len(d1) > o2:
            raise FactoryError("%s at 0x%x overlaps %s at 0x%x" % (w1, o1, w2, o2))
    end = regs[-1][0] + len(regs[-1][1])
    if end > size:
        raise FactoryError("the image ends at 0x%x, past the flash size 0x%x" % (end, size))
    for e in table:
        if e["offset"] + e["size"] > size:
            raise FactoryError("partition %s ends past the flash size" % e["label"])
        for off, data, what in regs:
            if off == e["offset"] and len(data) > e["size"]:
                raise FactoryError("%s: %d octets do not fit the %s partition (%d)" % (what, len(data), e["label"], e["size"]))
            if off > e["offset"] and off < e["offset"] + e["size"]:
                raise FactoryError("%s at 0x%x starts inside partition %s" % (what, off, e["label"]))
    return end


def build_image(app_dir, rcv_dir):
    regs, size, table = regions(app_dir, rcv_dir)
    end = check(regs, size, table)
    img = bytearray(b"\xff" * end)
    for off, data, what in regs:
        img[off:off + len(data)] = data
    return bytes(img), regs, size


def write_pieces(img, d):
    os.makedirs(d, exist_ok=True)
    names = []
    for off in range(0, len(img), PIECE):
        chunk = img[off:off + PIECE]
        if chunk.count(0xFF) == len(chunk):
            continue
        name = os.path.join(d, "0x%06x.bin" % off)
        with open(name, "wb") as f:
            f.write(chunk)
        names.append(name)
    return names


def main(argv):
    out, pieces, dirs = None, None, []
    args = list(argv[1:])
    while args:
        a = args.pop(0)
        if a == "-o" and args:
            out = args.pop(0)
        elif a == "--pieces" and args:
            pieces = args.pop(0)
        elif a.startswith("-"):
            sys.stderr.write(__doc__.split("\n\n")[1] + "\n")
            return 2
        else:
            dirs.append(a)
    if out is None or len(dirs) != 2:
        sys.stderr.write(__doc__.split("\n\n")[1] + "\n")
        return 2
    try:
        img, regs, size = build_image(dirs[0], dirs[1])
    except (FactoryError, OSError) as e:
        sys.stderr.write("factory_image.py: %s\n" % e)
        return 2
    with open(out, "wb") as f:
        f.write(img)
    for off, data, what in regs:
        sys.stderr.write("  0x%06x %8d  %s\n" % (off, len(data), what))
    sys.stderr.write("%s: %d octets for offset 0x0 (flash %d)\n" % (out, len(img), size))
    if pieces:
        names = write_pieces(img, pieces)
        sys.stderr.write("%d pieces of up to %d octets in %s\n" % (len(names), PIECE, pieces))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
