#!/usr/bin/env python3
"""Size table of one or more firmware build directories, and the slot ceiling.

    tools/size_report.py [--baseline DIR] [--check] [--archives N] DIR...

For each build directory the report shows the byte size of the application
image (the .bin written to flash), the flash code and read-only data, the
IRAM and DRAM left over, and the largest archives by the bytes they put
into the image. With --baseline every value is followed by its difference
to the baseline build. Every image is compared with the ceiling of the
application slot (the slot less a reserve for growth); with --check the
script exits with status 1 when an image is above it.

The sizes come from ESP-IDF's size tool (python -m esp_idf_size, run on the
build's link map). Its JSON output is cached in <DIR>/size-report/ and
reused while it is newer than the map, so the report also runs on a build
directory without the ESP-IDF environment once the cache exists. The
script itself imports nothing from ESP-IDF.
"""

import argparse
import json
import os
import subprocess
import sys

# --- Slot ceiling ----------------------------------------------------------------

# The application slot (ota_0 of partitions.csv) less a reserve for growth
# (an ESP-IDF pin that moves, library updates).
APP_SLOT_BYTES = 0x300000
APP_SLOT_RESERVE = 256 * 1024


def read_sdkconfig(path):
    """Return {symbol: value} of an sdkconfig file. Symbols written as
    '# CONFIG_X is not set' map to 'n'; quoted strings are unquoted."""
    cfg = {}
    with open(path, encoding="utf-8") as f:
        for line in f:
            line = line.strip()
            if line.startswith("# CONFIG_") and line.endswith(" is not set"):
                cfg[line[2:-len(" is not set")]] = "n"
                continue
            if not line.startswith("CONFIG_") or "=" not in line:
                continue
            key, value = line.split("=", 1)
            if len(value) >= 2 and value[0] == value[-1] == '"':
                value = value[1:-1]
            cfg[key] = value
    return cfg


def slot_ceiling():
    return APP_SLOT_BYTES - APP_SLOT_RESERVE


# --- Reading a build directory ------------------------------------------------

CACHE_DIR = "size-report"


def _size_json(build_dir, map_file, name, extra_args, size_python):
    """JSON output of esp_idf_size for the map file, from the cache if it is
    newer than the map, otherwise generated (and cached)."""
    cache = os.path.join(build_dir, CACHE_DIR, name)
    have_map = os.path.exists(map_file)
    if os.path.exists(cache) and (not have_map or os.path.getmtime(cache) >= os.path.getmtime(map_file)):
        with open(cache, encoding="utf-8") as f:
            return json.load(f)
    if not have_map:
        raise SystemExit(f"size_report: {build_dir}: no link map ({map_file}) and no cached size data")
    os.makedirs(os.path.dirname(cache), exist_ok=True)
    cmd = [size_python, "-m", "esp_idf_size", "--format", "json2", *extra_args, "-o", cache, map_file]
    try:
        subprocess.run(cmd, check=True, stdout=subprocess.DEVNULL)
    except (OSError, subprocess.CalledProcessError) as e:
        raise SystemExit(f"size_report: {' '.join(cmd)} failed ({e}); run it in the ESP-IDF environment "
                         "(. <idf>/export.sh) or pass --size-python")
    with open(cache, encoding="utf-8") as f:
        return json.load(f)


def _layout(summary, name):
    for mem in summary.get("layout", []):
        if mem.get("name") == name:
            return mem
    return {}


def archive_image_bytes(entry):
    """Bytes an archive puts into the image: every section except .bss and
    the no-init sections, which take RAM but no flash."""
    total = 0
    for mem in entry.get("memory_types", {}).values():
        for sec_name, sec in mem.get("sections", {}).items():
            if sec_name.endswith(".bss") or "noinit" in sec_name:
                continue
            total += sec.get("size", 0)
    return total


def short_archive_name(path):
    return os.path.basename(path)


def load_build(build_dir, size_python=sys.executable):
    desc_path = os.path.join(build_dir, "project_description.json")
    if not os.path.exists(desc_path):
        raise SystemExit(f"size_report: {build_dir} is not a configured build directory "
                         "(no project_description.json)")
    with open(desc_path, encoding="utf-8") as f:
        desc = json.load(f)
    project = desc.get("project_name", "")
    app_bin = os.path.join(build_dir, desc.get("app_bin", project + ".bin"))
    map_file = os.path.join(build_dir, project + ".map")
    if not os.path.exists(app_bin):
        raise SystemExit(f"size_report: {app_bin} does not exist; build first")

    summary = _size_json(build_dir, map_file, "summary.json", [], size_python)
    archives = _size_json(build_dir, map_file, "archives.json", ["--archives"], size_python)

    iram = _layout(summary, "IRAM")
    dram = _layout(summary, "DRAM")
    overlay = ""
    olist = os.path.join(build_dir, "overlay-list.txt")
    if os.path.exists(olist):
        with open(olist, encoding="utf-8") as f:
            overlay = f.read().strip()
    cfg = read_sdkconfig(os.path.join(build_dir, "sdkconfig"))
    if cfg.get("CONFIG_COMPILER_OPTIMIZATION_SIZE") == "y":
        opt = "-Os"
    elif cfg.get("CONFIG_COMPILER_OPTIMIZATION_PERF") == "y":
        opt = "-O2"
    elif cfg.get("CONFIG_COMPILER_OPTIMIZATION_DEBUG") == "y":
        opt = "-Og"
    else:
        opt = "?"
    return {
        "dir": build_dir,
        "name": os.path.basename(os.path.normpath(build_dir)),
        "overlay": overlay,
        "opt": opt,
        "cfg": cfg,
        "metrics": {
            "image bytes": os.path.getsize(app_bin),
            "flash code": _layout(summary, "Flash Code").get("used", 0),
            "flash data (rodata)": _layout(summary, "Flash Data").get("used", 0),
            "IRAM free": iram.get("free", 0),
            "DRAM free": dram.get("free", 0),
        },
        "archives": {short_archive_name(k): archive_image_bytes(v) for k, v in archives.items()},
    }


# --- Output -------------------------------------------------------------------

def _cell(value, base):
    if base is None:
        return f"{value}"
    d = value - base
    return f"{value} ({d:+d})"


def format_table(builds, baseline=None, n_archives=25):
    headers = ["", *(b["name"] for b in builds)]
    rows = [
        ["optimisation", *(b["opt"] for b in builds)],
        ["overlays", *((b["overlay"] or "-") for b in builds)],
    ]
    if baseline is not None:
        headers.insert(1, f"{baseline['name']} (baseline)")
        for r, v in zip(rows, (baseline["opt"], baseline["overlay"] or "-")):
            r.insert(1, v)
    for metric in builds[0]["metrics"]:
        row = [metric]
        if baseline is not None:
            row.append(str(baseline["metrics"][metric]))
        base = baseline["metrics"][metric] if baseline is not None else None
        row += [_cell(b["metrics"][metric], base) for b in builds]
        rows.append(row)

    every = list(builds) + ([baseline] if baseline is not None else [])
    names = set()
    for b in every:
        names.update(b["archives"])
    largest = sorted(names, key=lambda n: (-max(b["archives"].get(n, 0) for b in every), n))[:n_archives]
    rows.append([f"largest archives (image bytes, top {len(largest)})", *[""] * (len(headers) - 1)])
    for n in largest:
        row = ["  " + n]
        base = None
        if baseline is not None:
            base = baseline["archives"].get(n, 0)
            row.append(str(base))
        row += [_cell(b["archives"].get(n, 0), base) for b in builds]
        rows.append(row)

    widths = [max(len(str(r[i])) for r in [headers, *rows]) for i in range(len(headers))]
    out = []
    fmt = lambda r: "  ".join(str(c).ljust(widths[0]) if i == 0 else str(c).rjust(widths[i])
                              for i, c in enumerate(r)).rstrip()
    out.append(fmt(headers))
    out.append(fmt(["-" * w for w in widths]))
    out.extend(fmt(r) for r in rows)
    return "\n".join(out)


def format_ceiling(build):
    """(line, within) for one build: the image against the slot ceiling."""
    image = build["metrics"]["image bytes"]
    ceiling = slot_ceiling()
    margin = ceiling - image
    within = margin >= 0
    return (f"{build['name']}: image {image}, ceiling {ceiling} (slot {APP_SLOT_BYTES} less "
            f"{APP_SLOT_RESERVE}), margin {margin:+d}{'' if within else ', ABOVE the ceiling'}", within)


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    p.add_argument("build_dirs", nargs="+", metavar="DIR", help="build directory")
    p.add_argument("--baseline", metavar="DIR", help="print differences against this build directory")
    p.add_argument("--check", action="store_true", help="exit with status 1 when an image is above the ceiling")
    p.add_argument("--archives", type=int, default=25, metavar="N", help="number of archives listed (default 25)")
    p.add_argument("--size-python", default=sys.executable, metavar="PYTHON",
                   help="Python that has esp_idf_size installed (default: this one)")
    args = p.parse_args(argv)

    baseline = load_build(args.baseline, args.size_python) if args.baseline else None
    builds = [load_build(d, args.size_python) for d in args.build_dirs]
    print(format_table(builds, baseline, args.archives))
    print()
    ok = True
    for b in builds:
        line, within = format_ceiling(b)
        print(line)
        ok = ok and within
    return 0 if ok or not args.check else 1

if __name__ == "__main__":
    sys.exit(main())
