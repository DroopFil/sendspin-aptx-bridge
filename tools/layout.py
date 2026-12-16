#!/usr/bin/env python3
"""Read a built ESP-IDF partition table and answer where a partition lies.

    tools/layout.py <table> offset <subtype>     e.g. 0x10000
    tools/layout.py <table> size <subtype>       e.g. 0x300000
    tools/layout.py <table> layout               factory | B | other
    tools/layout.py <table> json                 every entry, and the layout

<table> is a binary partition table (partition-table.bin) or a build
directory holding partition_table/partition-table.bin.

<subtype> names an application partition (factory, ota_0 .. ota_15, test)
or a data partition (ota, phy, nvs, coredump, nvs_keys, efuse, undefined,
fat, spiffs, littlefs, ...). The names do not overlap, so the type follows
from the name. "otadata" is accepted for the data partition of subtype ota.
When the table has no such partition, offset and size print nothing and
exit with status 1; a damaged table exits with status 2.

Layouts:
    factory  one factory application partition, no OTA slot (the layout
             of images without update support)
    B        ota_0 (the application), a smaller ota_1 (the recovery image)
             and otadata, no factory partition: the update layout
             (partitions.csv)
    other    anything else

Plain Python: the binary format is parsed here (32-octet entries, an
optional MD5 entry, 0xFF end marker; ESP-IDF's gen_esp32part.py), so the
script runs without the ESP-IDF environment.
"""

import hashlib
import json
import os
import struct
import sys

TABLE_REL = os.path.join("partition_table", "partition-table.bin")
ENTRY_LEN = 32
MAX_TABLE_LEN = 0xC00
MAGIC = b"\xaa\x50"
MD5_MAGIC = b"\xeb\xeb"

APP, DATA = 0x00, 0x01
APP_SUBTYPES = {"factory": 0x00, "test": 0x20}
APP_SUBTYPES.update({"ota_%d" % i: 0x10 + i for i in range(16)})
DATA_SUBTYPES = {
    "ota": 0x00, "phy": 0x01, "nvs": 0x02, "coredump": 0x03, "nvs_keys": 0x04,
    "efuse": 0x05, "undefined": 0x06, "esphttpd": 0x80, "fat": 0x81,
    "spiffs": 0x82, "littlefs": 0x83, "tee_ota": 0x90,
}
ALIASES = {"otadata": "ota"}


class TableError(Exception):
    pass


def subtype_name(ptype, subtype):
    names = APP_SUBTYPES if ptype == APP else DATA_SUBTYPES if ptype == DATA else {}
    for name, value in names.items():
        if value == subtype:
            return name
    return "0x%02x" % subtype


def type_name(ptype):
    return {APP: "app", DATA: "data", 0x02: "bootloader", 0x03: "partition_table"}.get(ptype, "0x%02x" % ptype)


def parse(blob):
    """Return the entries of a binary partition table as a list of dicts."""
    entries = []
    md5 = hashlib.md5()
    for pos in range(0, min(len(blob), MAX_TABLE_LEN), ENTRY_LEN):
        raw = blob[pos:pos + ENTRY_LEN]
        if len(raw) != ENTRY_LEN:
            break
        if raw == b"\xff" * ENTRY_LEN:
            if not entries:
                raise TableError("empty partition table")
            return entries
        if raw[:2] == MD5_MAGIC:
            if raw[16:] != md5.digest():
                raise TableError("MD5 of the partition table does not match")
            continue
        if raw[:2] != MAGIC:
            raise TableError("entry %d: bad magic %s" % (pos // ENTRY_LEN, raw[:2].hex()))
        md5.update(raw)
        _, ptype, subtype, offset, size, label, flags = struct.unpack("<2sBBLL16sL", raw)
        entries.append({
            "label": label.split(b"\0", 1)[0].decode("ascii", "replace"),
            "type": type_name(ptype),
            "subtype": subtype_name(ptype, subtype),
            "type_id": ptype,
            "subtype_id": subtype,
            "offset": offset,
            "size": size,
            "flags": flags,
        })
    raise TableError("partition table has no end marker")


def load(path):
    """Read a table from a partition-table.bin or a build directory."""
    if os.path.isdir(path):
        path = os.path.join(path, TABLE_REL)
    try:
        with open(path, "rb") as f:
            return parse(f.read(0x1000))
    except OSError as e:
        raise TableError("cannot read %s: %s" % (path, e.strerror))


def resolve(name):
    """(type id, subtype id) of a subtype name."""
    name = ALIASES.get(name, name)
    if name in APP_SUBTYPES:
        return APP, APP_SUBTYPES[name]
    if name in DATA_SUBTYPES:
        return DATA, DATA_SUBTYPES[name]
    raise TableError("unknown partition subtype '%s'" % name)


def find(entries, name):
    """First entry of the given subtype name, or None (as the bootloader and
    esp_partition_find_first() take the first one)."""
    ptype, subtype = resolve(name)
    for e in entries:
        if e["type_id"] == ptype and e["subtype_id"] == subtype:
            return e
    return None


def layout(entries):
    apps = [e for e in entries if e["type_id"] == APP]
    ota_slots = [e for e in apps if 0x10 <= e["subtype_id"] < 0x20]
    has_factory = find(entries, "factory") is not None
    has_otadata = find(entries, "ota") is not None
    if has_factory and not ota_slots and not has_otadata:
        return "factory"
    if not has_factory and len(ota_slots) == 2 and has_otadata:
        slot0, slot1 = find(entries, "ota_0"), find(entries, "ota_1")
        if slot0 is not None and slot1 is not None and slot1["size"] < slot0["size"]:
            return "B"
    return "other"


def main(argv):
    if len(argv) < 3 or argv[2] not in ("offset", "size", "layout", "json") \
            or (argv[2] in ("offset", "size")) != (len(argv) == 4) \
            or (argv[2] in ("layout", "json") and len(argv) != 3):
        sys.stderr.write(__doc__.split("\n\n")[1] + "\n")
        return 2
    try:
        entries = load(argv[1])
        what = argv[2]
        if what == "layout":
            print(layout(entries))
        elif what == "json":
            print(json.dumps({"layout": layout(entries), "partitions": entries}, indent=2))
        else:
            e = find(entries, argv[3])
            if e is None:
                return 1
            print("0x%x" % e[what])
    except TableError as e:
        sys.stderr.write("layout.py: %s\n" % e)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
