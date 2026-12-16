#!/usr/bin/env python3
"""Decide which images tools/flash.sh writes, and where.

    tools/flash_plan.py [--app-only | --recovery-only] [--init-otadata]
                        --stage DIR <build-dir> [<build-dir>]

Copies the images into DIR and prints the esptool arguments, one per line
(chip and reset options, "write-flash", flash settings, then offset and
file name pairs). A summary of what goes where is printed on stderr.

Placement follows the partition table of the build (tools/layout.py), not
the offset ESP-IDF chose (ESP-IDF places every image at the first
application partition).

    recovery project (aptx_recovery)  -> ota_1; refused unless the table
                                         is layout B
    any other project (the bridge and its variants, the benchmark,
    test applications)
                                      -> ota_0; in the single-factory
                                         layout of older builds, factory

Images per mode:

    default          from the bridge build (aptx_bridge): bootloader,
                     partition table and its application; from a recovery
                     build: the recovery image, plus bootloader and table
                     when no bridge build is given; from any other project:
                     its application only
    --app-only       exactly one application build; its image only
    --recovery-only  exactly one recovery build; its image only
    --init-otadata   additionally otadata. In layout B it holds both
                     entries as the update calls would leave them: the
                     recovery slot's with sequence 2 and the application's
                     with sequence 3, both VALID. The bootloader starts the
                     application; when a later application does not confirm
                     itself, the rollback finds recovery's entry. (Blank
                     otadata would start the application too, but a rollback
                     would then find no other entry and start the
                     unconfirmed application again.) In other layouts the
                     partition is written blank. Without the option otadata
                     is never written, even when the build lists
                     ota_data_initial.bin.

Two build directories (one application and one recovery build) must carry
the same partition table.
"""

import binascii
import json
import os
import shutil
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import layout  # noqa: E402

RECOVERY_PROJECT = "aptx_recovery"
SYSTEM_PROJECTS = ("aptx_bridge", RECOVERY_PROJECT)


class PlanError(Exception):
    pass


# otadata: two flash sectors, one entry at the start of each (ESP-IDF's
# esp_ota_select_entry_t: sequence, 20-octet label, state, CRC-32 of the
# sequence). Sequence n selects OTA slot (n - 1) % 2; the bootloader takes
# the valid entry with the highest sequence.
OTADATA_SECTOR = 0x1000
OTA_IMG_VALID = 2


def otadata_entry(seq, state=OTA_IMG_VALID):
    crc = binascii.crc32(struct.pack("<I", seq), 0xFFFFFFFF)
    return struct.pack("<I20sII", seq, b"\xff" * 20, state, crc)


def otadata_initial(size):
    """otadata for layout B: application (ota_0, sequence 3) active,
    recovery (ota_1, sequence 2) behind it, both VALID."""
    if size < 2 * OTADATA_SECTOR:
        raise PlanError("otadata partition of %d octets is smaller than two sectors" % size)
    blob = bytearray(b"\xff" * size)
    blob[0:32] = otadata_entry(3)
    blob[OTADATA_SECTOR:OTADATA_SECTOR + 32] = otadata_entry(2)
    return bytes(blob)


class Build:
    def __init__(self, path):
        self.path = os.path.abspath(path)
        try:
            with open(os.path.join(self.path, "project_description.json")) as f:
                desc = json.load(f)
            with open(os.path.join(self.path, "flasher_args.json")) as f:
                self.args = json.load(f)
        except (OSError, ValueError) as e:
            raise PlanError("%s: not a finished ESP-IDF build (%s)" % (path, e))
        self.project = desc.get("project_name", "")
        self.app_bin = desc.get("app_bin", "")
        try:
            self.table = layout.load(self.path)
            with open(os.path.join(self.path, layout.TABLE_REL), "rb") as f:
                self.table_bin = f.read()
        except (layout.TableError, OSError) as e:
            raise PlanError("%s: %s" % (path, e))
        self.recovery = self.project == RECOVERY_PROJECT
        # Chip-revision settings; None when the build has no sdkconfig.json.
        self.chip = None
        try:
            with open(os.path.join(self.path, "config", "sdkconfig.json")) as f:
                cfg = json.load(f)
            self.chip = (cfg.get("ESP32_REV_MIN_FULL"), bool(cfg.get("SPIRAM_CACHE_WORKAROUND")))
        except (OSError, ValueError):
            pass

    def file(self, rel):
        p = os.path.join(self.path, rel)
        if not os.path.isfile(p):
            raise PlanError("%s missing; build first" % p)
        return p

    def section(self, name):
        s = self.args.get(name)
        if not s or "offset" not in s or "file" not in s:
            raise PlanError("%s: flasher_args.json has no %s entry" % (self.path, name))
        return int(s["offset"], 16), self.file(s["file"])


def slot_of(build):
    """(partition name, entry) the build's image belongs in."""
    t = build.table
    if build.recovery:
        if layout.layout(t) != "B":
            raise PlanError("%s: the partition table is not layout B (no recovery slot ota_1 next to the "
                            "application); a recovery image would overwrite the application" % build.path)
        return "ota_1", layout.find(t, "ota_1")
    e = layout.find(t, "ota_0")
    if e is not None:
        return "ota_0", e
    e = layout.find(t, "factory")
    if e is not None and layout.layout(t) == "factory":
        return "factory", e
    raise PlanError("%s: the partition table has neither ota_0 nor a single factory partition" % build.path)


def make_plan(paths, mode="default", init_otadata=False):
    """List of (offset, source path or bytes for generated otadata, size,
    what), and the build whose esptool settings apply."""
    builds = [Build(p) for p in paths]
    apps = [b for b in builds if not b.recovery]
    recs = [b for b in builds if b.recovery]
    if not builds:
        raise PlanError("no build directory given")
    if len(apps) > 1 or len(recs) > 1:
        raise PlanError("at most one application build and one recovery build")
    if mode == "app-only" and (len(apps) != 1 or recs):
        raise PlanError("--app-only takes exactly one application build")
    if mode == "recovery-only" and (len(recs) != 1 or apps):
        raise PlanError("--recovery-only takes exactly one recovery build")
    if len(builds) == 2 and builds[0].table_bin != builds[1].table_bin:
        raise PlanError("%s and %s were built with different partition tables" % (builds[0].path, builds[1].path))
    # Recovery must start on every chip the application starts on, and run
    # with the same external-RAM workaround: a pair built for different
    # chip revisions leaves the older chips without a working recovery.
    if len(builds) == 2 and builds[0].chip and builds[1].chip and builds[0].chip != builds[1].chip:
        a, r = (apps[0], recs[0])
        raise PlanError("%s (minimum revision %s, cache workaround %s) and %s (minimum revision %s, cache "
                        "workaround %s) were built for different chip revisions; build recovery with the "
                        "same rev overlay as the application"
                        % (a.path, a.chip[0], a.chip[1], r.path, r.chip[0], r.chip[1]))

    table = builds[0].table
    items = []

    system = None
    if mode == "default":
        if apps and apps[0].project in SYSTEM_PROJECTS:
            system = apps[0]
        elif recs:
            system = recs[0]
    if system is not None:
        off, f = system.section("bootloader")
        items.append((off, f, os.path.getsize(f), "bootloader (%s)" % system.project))
        off, f = system.section("partition-table")
        items.append((off, f, os.path.getsize(f), "partition table (%s, layout %s)" % (system.project, layout.layout(table))))

    if mode != "recovery-only":
        for b in apps:
            name, e = slot_of(b)
            f = b.file(b.app_bin)
            items.append((e["offset"], f, os.path.getsize(f), "%s in %s" % (b.project, name)))
    if mode != "app-only":
        for b in recs:
            name, e = slot_of(b)
            f = b.file(b.app_bin)
            items.append((e["offset"], f, os.path.getsize(f), "%s in %s" % (b.project, name)))

    for off, f, size, what in items:
        if isinstance(f, bytes):
            continue
        for e in table:
            if e["offset"] == off and e["type"] == "app" and size > e["size"]:
                raise PlanError("%s: %d octets do not fit the %s partition (%d)" % (f, size, e["label"], e["size"]))

    if init_otadata:
        e = layout.find(table, "ota")
        if e is None:
            raise PlanError("--init-otadata: the partition table has no otadata partition")
        if layout.layout(table) == "B":
            items.append((e["offset"], otadata_initial(e["size"]), e["size"],
                          "otadata (application active, recovery behind it)"))
        else:
            items.append((e["offset"], b"\xff" * e["size"], e["size"], "blank otadata"))

    items.sort(key=lambda it: it[0])
    for a, b in zip(items, items[1:]):
        if a[0] + a[2] > b[0]:
            raise PlanError("%s at 0x%x overlaps %s at 0x%x" % (a[3], a[0], b[3], b[0]))
    settings = system or (apps[0] if apps else recs[0])
    return items, settings


def esptool_args(items, settings, stage):
    """Copy the images into stage; return the esptool argument list."""
    x = settings.args["extra_esptool_args"]
    out = ["--chip", x["chip"], "--before", x["before"], "--after", x["after"]]
    if not x.get("stub", True):
        out.append("--no-stub")
    out.append("write-flash")
    out += settings.args["write_flash_args"]
    for off, f, size, what in items:
        name = "0x%x_%s" % (off, "otadata.bin" if isinstance(f, bytes) else os.path.basename(f))
        dst = os.path.join(stage, name)
        if isinstance(f, bytes):
            with open(dst, "wb") as fh:
                fh.write(f)
        else:
            shutil.copyfile(f, dst)
        out += ["0x%x" % off, name]
    return out


def main(argv):
    mode, init, stage, paths = "default", False, None, []
    args = list(argv[1:])
    while args:
        a = args.pop(0)
        if a == "--app-only":
            mode = "app-only" if mode == "default" else "conflict"
        elif a == "--recovery-only":
            mode = "recovery-only" if mode == "default" else "conflict"
        elif a == "--init-otadata":
            init = True
        elif a == "--stage" and args:
            stage = args.pop(0)
        elif a.startswith("-"):
            sys.stderr.write("flash_plan.py: unknown option %s\n" % a)
            return 2
        else:
            paths.append(a)
    if mode == "conflict" or stage is None or not paths:
        sys.stderr.write(__doc__.split("\n\n")[1] + "\n")
        return 2
    try:
        items, settings = make_plan(paths, mode, init)
        out = esptool_args(items, settings, stage)
    except PlanError as e:
        sys.stderr.write("flash.sh: %s\n" % e)
        return 2
    for off, f, size, what in items:
        sys.stderr.write("flash.sh:   0x%06x %8d  %s\n" % (off, size, what))
    print("\n".join(out))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
