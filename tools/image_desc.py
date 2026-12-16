#!/usr/bin/env python3
"""Print project, version and update capabilities of an ESP32 app image.

Usage: image_desc.py [--allow-missing] [--require-caps CAP[,CAP...]]
                     [--project NAME] IMAGE.bin

Reads the application image a build writes (for example
build-wrover/aptx_bridge.bin, the release "-app.bin"), checks its format
(segments, checksum, appended SHA-256) and reads the application
description and the bridge project descriptor (components/ota/core/
ota_image.h: magic "BRDC", version, capability bits) that the linker places
at image offset 288, directly behind the application description.

An image without the descriptor was built before update support existed;
the update paths refuse it, so a release image that loses its descriptor
(dropped by the linker, or moved by a change of the linker script) could
never be installed over the air. tools/ci/package.sh runs it on every
release image to catch that.

Exit status:
  0  valid image with the descriptor (and the required capabilities)
  1  descriptor missing, not at offset 288, or a required capability absent
  2  not a valid application image, wrong project, or a usage error
"""

import argparse
import hashlib
import struct
import sys

IMAGE_MAGIC = 0xE9
MAX_SEGMENTS = 16
HEADER_LEN = 24
SEG_HEADER_LEN = 8
APP_DESC_OFFSET = 32
APP_DESC_LEN = 256
APP_DESC_MAGIC = 0xABCD5432
HASH_LEN = 32
CHECKSUM_INITIAL = 0xEF

DESC_OFFSET = 288
DESC_MAGIC = 0x43445242  # "BRDC" little-endian
DESC_LEN = 16

CAPS = {"confirms": 0x0001}

CHIPS = {
    0x0000: "esp32", 0x0002: "esp32s2", 0x0005: "esp32c3", 0x0009: "esp32s3",
    0x000C: "esp32c2", 0x000D: "esp32c6", 0x0010: "esp32h2", 0x0012: "esp32p4",
    0x0017: "esp32c5", 0x0014: "esp32c61",
}


class ImageError(Exception):
    """The data is not a valid application image."""


def _text(raw):
    return raw.split(b"\0", 1)[0].decode("utf-8", errors="replace")


def _desc_at(data, off):
    """(version, caps) of a descriptor at off, or None."""
    if off + DESC_LEN > len(data):
        return None
    magic, version, caps = struct.unpack_from("<IHH", data, off)
    if magic != DESC_MAGIC or version < 1:
        return None
    return version, caps


def parse(data):
    """Check an image and return a dict describing it; raise ImageError."""
    if len(data) < DESC_OFFSET + DESC_LEN:
        raise ImageError("too short for an application image (%d octets)" % len(data))
    if data[0] != IMAGE_MAGIC:
        raise ImageError("no image header (first octet 0x%02x, expected 0x%02x)"
                         % (data[0], IMAGE_MAGIC))
    nseg = data[1]
    chip_id = struct.unpack_from("<H", data, 12)[0]
    hash_appended = data[23]
    if nseg == 0 or nseg > MAX_SEGMENTS:
        raise ImageError("impossible segment count %d" % nseg)

    segments = []
    off = HEADER_LEN
    xsum = CHECKSUM_INITIAL
    for i in range(nseg):
        if off + SEG_HEADER_LEN > len(data):
            raise ImageError("data ends in the header of segment %d" % i)
        load, length = struct.unpack_from("<II", data, off)
        off += SEG_HEADER_LEN
        if length % 4:
            raise ImageError("segment %d has an unaligned length %d" % (i, length))
        if off + length > len(data):
            raise ImageError("segment %d runs past the end of the data" % i)
        segments.append((off, load, length))
        for b in data[off:off + length]:
            xsum ^= b
        off += length

    end = (off + 1 + 15) & ~15
    if end > len(data):
        raise ImageError("data ends before the checksum")
    if data[end - 1] != xsum:
        raise ImageError("checksum 0x%02x does not match the segment data (0x%02x)"
                         % (data[end - 1], xsum))
    if hash_appended != 1:
        raise ImageError("no appended SHA-256 (hash_appended=%d)" % hash_appended)
    if end + HASH_LEN > len(data):
        raise ImageError("data ends in the appended SHA-256")
    digest = bytes(data[end:end + HASH_LEN])
    if hashlib.sha256(data[:end]).digest() != digest:
        raise ImageError("appended SHA-256 does not match the image")

    seg0_off, _, seg0_len = segments[0]
    if seg0_off != APP_DESC_OFFSET or seg0_len < APP_DESC_LEN:
        raise ImageError("first segment too short for the application description")
    if struct.unpack_from("<I", data, APP_DESC_OFFSET)[0] != APP_DESC_MAGIC:
        raise ImageError("no application description at offset %d" % APP_DESC_OFFSET)

    info = {
        "project": _text(data[APP_DESC_OFFSET + 48:APP_DESC_OFFSET + 80]),
        "version": _text(data[APP_DESC_OFFSET + 16:APP_DESC_OFFSET + 48]),
        "idf_ver": _text(data[APP_DESC_OFFSET + 112:APP_DESC_OFFSET + 144]),
        "chip_id": chip_id,
        "chip": CHIPS.get(chip_id, "unknown"),
        "image_len": end + HASH_LEN,
        "file_len": len(data),
        "sha256": digest.hex(),
        "desc": None,
        "desc_elsewhere": None,
    }

    seg0_end = seg0_off + seg0_len
    if seg0_end >= DESC_OFFSET + DESC_LEN:
        found = _desc_at(data, DESC_OFFSET)
        if found:
            info["desc"] = {"offset": DESC_OFFSET, "version": found[0], "caps": found[1]}
    if info["desc"] is None:
        # Look for a descriptor that the linker placed somewhere else in the
        # read-only data, so the report can say "moved" rather than "missing".
        start = APP_DESC_OFFSET + APP_DESC_LEN
        pos = data.find(struct.pack("<I", DESC_MAGIC), start, seg0_end)
        while pos >= 0:
            found = _desc_at(data, pos)
            if found and pos % 4 == 0:
                info["desc_elsewhere"] = {"offset": pos, "version": found[0], "caps": found[1]}
                break
            pos = data.find(struct.pack("<I", DESC_MAGIC), pos + 1, seg0_end)
    return info


def caps_text(caps):
    names = [n for n, bit in sorted(CAPS.items(), key=lambda kv: kv[1]) if caps & bit]
    unknown = caps & ~sum(CAPS.values())
    if unknown:
        names.append("0x%04x" % unknown)
    return "0x%04x (%s)" % (caps, ", ".join(names) if names else "none")


def parse_caps(text):
    mask = 0
    for name in filter(None, (t.strip() for t in text.split(","))):
        if name not in CAPS:
            raise argparse.ArgumentTypeError(
                "unknown capability '%s' (known: %s)" % (name, ", ".join(sorted(CAPS))))
        mask |= CAPS[name]
    return mask


def main(argv=None):
    ap = argparse.ArgumentParser(
        description="Print project, version and update capabilities of an ESP32 app image.")
    ap.add_argument("image", help="application image (.bin)")
    ap.add_argument("--allow-missing", action="store_true",
                    help="report an image without descriptor, do not fail on it")
    ap.add_argument("--require-caps", type=parse_caps, default=0, metavar="CAP[,CAP...]",
                    help="fail unless the descriptor has these capabilities (%s)"
                    % ", ".join(sorted(CAPS)))
    ap.add_argument("--project", help="fail unless the image belongs to this project")
    args = ap.parse_args(argv)

    try:
        with open(args.image, "rb") as f:
            data = f.read()
    except OSError as e:
        print("image_desc: %s" % e, file=sys.stderr)
        return 2
    try:
        info = parse(data)
    except ImageError as e:
        print("image_desc: %s: %s" % (args.image, e), file=sys.stderr)
        return 2

    print("project:      %s" % info["project"])
    print("version:      %s" % info["version"])
    print("chip:         %s (0x%04x)" % (info["chip"], info["chip_id"]))
    print("esp-idf:      %s" % info["idf_ver"])
    print("image:        %d octets%s" % (
        info["image_len"],
        "" if info["file_len"] == info["image_len"]
        else ", file %d octets" % info["file_len"]))
    print("sha256:       %s" % info["sha256"])
    desc = info["desc"]
    if desc:
        print("descriptor:   version %d at offset %d" % (desc["version"], desc["offset"]))
        print("capabilities: %s" % caps_text(desc["caps"]))
    elif info["desc_elsewhere"]:
        other = info["desc_elsewhere"]
        print("descriptor:   at offset %d, expected %d" % (other["offset"], DESC_OFFSET))
    else:
        print("descriptor:   none (built without update support)")

    if args.project is not None and info["project"] != args.project:
        print("image_desc: project is '%s', expected '%s'" % (info["project"], args.project),
              file=sys.stderr)
        return 2
    if info["desc_elsewhere"]:
        print("image_desc: the project descriptor is not at offset %d; the update paths "
              "will treat this image as one without update support" % DESC_OFFSET,
              file=sys.stderr)
        return 1
    if desc is None:
        if args.allow_missing and not args.require_caps:
            return 0
        print("image_desc: no project descriptor at offset %d" % DESC_OFFSET, file=sys.stderr)
        return 1
    missing = args.require_caps & ~desc["caps"]
    if missing:
        print("image_desc: capabilities missing: %s" % caps_text(missing), file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
