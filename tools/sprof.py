#!/usr/bin/env python3
"""Sampling profile report.

Reads the dump of the sampling profiler (CONFIG_SPROF_SAMPLER, console
command "sprof dump": lines PSTAT, PN, P0, P1, PEND) from a console
capture, maps every sampled address to its function, input section,
library and memory (IRAM, flash, ROM) with the ELF and the linker map, and prints
per core: the share per task, per memory, per library and per function,
the share that lands right after an interrupt-unmasking instruction (code
that ran with interrupts masked shows up there), and the ranking of
flash-resident functions by samples per byte with the cumulative curve
"bytes moved to IRAM -> share of the core now running from IRAM".

  tools/sprof.py CAPTURE --elf build/x.elf --map build/x.map [--core 0|1|-1]
        [--task NAME] [--top 40] [--rank 60] [--weight TASK=F]...
        [--fragment OUT.lf --budget BYTES [--fragment-core 0] [--tag NAME]
         [--exclude-lib LIB] [--exclude-sections-from OTHER.lf]]

--core -1 ranks both cores together (code memory is one pool); each
ranking entry notes which core its samples came from.

--fragment writes a linker fragment that places the top of the ranking
(within the budget) in IRAM. Entries name the exact input sections found
in the map, including .text.hot.* / .text.unlikely.* subsections and the
literal pools that go with them, through one [sections] entry per
section and a scheme that maps them to IRAM. Section names the fragment
grammar cannot express (compiler clones with '$') are skipped and listed.
Check the placement in the new map: an entry of ESP-IDF's own fragments
for the same object can take precedence.

Needs xtensa-esp32-elf-nm and -objdump on PATH (ESP-IDF environment).
"""
import argparse
import bisect
import collections
import re
import subprocess
import sys

IRAM = (0x40080000, 0x400C0000)
ROM = (0x40000000, 0x40070000)
FLASH = (0x400C2000, 0x40C00000)


def region(a):
    if IRAM[0] <= a < IRAM[1]:
        return "iram"
    if ROM[0] <= a < ROM[1]:
        return "rom"
    if FLASH[0] <= a < FLASH[1]:
        return "flash"
    return "other"


def parse_capture(path):
    names, samples, stat = {}, collections.Counter(), ""
    for line in open(path, errors="replace"):
        m = re.search(r"\b(PSTAT .*|PN \d+ \S+|P[01]( [0-9a-f]+:[0-9a-f]+)+|PEND)\s*$", line)
        if not m:
            continue
        t = m.group(1)
        if t.startswith("PSTAT"):
            stat = t
            samples.clear()
        elif t.startswith("PN"):
            _, k, n = t.split()
            names[int(k)] = n
        elif t.startswith("P0") or t.startswith("P1"):
            core = int(t[1])
            for kv in t.split()[1:]:
                k, c = kv.split(":")
                k, c = int(k, 16), int(c, 16)
                addr = 0x40000000 + ((k >> 6) << 2)
                samples[(core, addr, k & 63)] += c
    return stat, names, samples


def load_syms(elf):
    out = subprocess.run(["xtensa-esp32-elf-nm", "-n", "-S", "--defined-only", elf], capture_output=True,
                         text=True).stdout
    syms = []
    for line in out.splitlines():
        p = line.split()
        if len(p) == 4 and p[2] in "tTwW":
            a, s = int(p[0], 16), int(p[1], 16)
            if 0x40000000 <= a < 0x40C00000:
                syms.append((a, s, p[3]))
        elif len(p) == 3 and p[1] in "tTwWAa":
            a = int(p[0], 16)
            if 0x40000000 <= a < 0x40C00000:
                syms.append((a, 0, p[2]))
    syms.sort()
    return syms


def load_map(path):
    secs = []
    txt = open(path, errors="replace").read()
    start = txt.find("Linker script and memory map")
    txt = txt[start:]
    rx = re.compile(r"^ (\.[^\s]+)\s*\n?\s+0x([0-9a-f]+)\s+0x([0-9a-f]+)\s+(\S+)", re.M)
    for m in rx.finditer(txt):
        name, a, s, f = m.group(1), int(m.group(2), 16), int(m.group(3), 16), m.group(4)
        if s == 0 or not (0x40000000 <= a < 0x40C00000) or ".literal" in name:
            continue
        am = re.match(r"(?:.*/)?(lib[^/(]+\.a)\(([^)]+)\)", f)
        lib, obj = (am.group(1), am.group(2)) if am else (f.split("/")[-1], "")
        secs.append((a, s, name, lib, obj))
    secs.sort()
    return secs


def unmask_points(elf):
    """Addresses right after an instruction that may let a pending interrupt in."""
    out = subprocess.run(["xtensa-esp32-elf-objdump", "-d", "--no-show-raw-insn", elf], capture_output=True,
                         text=True).stdout
    pts, idle = set(), set()
    pend = 0
    kind = None
    for line in out.splitlines():
        m = re.match(r"\s*([0-9a-f]{8}):\s+(\S+)", line)
        if not m:
            continue
        a, ins = int(m.group(1), 16), m.group(2)
        if pend:
            (idle if kind == "idle" else pts).add(a)
            pend -= 1
        if ins in ("rsil", "wsr.ps") or (ins == "wsr" and line.rstrip().endswith("ps")):
            pend, kind = 2, "unmask"
        elif ins == "waiti":
            pend, kind = 1, "idle"
    return pts, idle


class Finder:
    def __init__(self, items):
        self.items = items
        self.starts = [x[0] for x in items]

    def find(self, a):
        i = bisect.bisect_right(self.starts, a) - 1
        if i < 0:
            return None
        x = self.items[i]
        if x[1] and a >= x[0] + x[1]:
            return None
        return x


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("capture")
    ap.add_argument("--elf", required=True)
    ap.add_argument("--map", required=True)
    ap.add_argument("--core", type=int, action="append", help="core 0, 1, or -1 for both together")
    ap.add_argument("--task", action="append")
    ap.add_argument("--top", type=int, default=40)
    ap.add_argument("--rank", type=int, default=60)
    ap.add_argument("--fragment")
    ap.add_argument("--budget", type=int, default=0)
    ap.add_argument("--fragment-core", type=int, default=0, help="ranking used for the fragment (-1: both cores)")
    ap.add_argument("--weight", action="append", default=[], metavar="TASK=FRACTION",
                    help="weight the samples of a task (e.g. its measured instruction-fetch stall fraction), so"
                         " the ranking estimates the time a move to IRAM can save rather than the time spent;"
                         " tasks not named keep weight 1")
    ap.add_argument("--exclude-sections-from", action="append", default=[],
                    help="fragment whose sections are already placed (counted once)")
    ap.add_argument("--tag", default="sprof", help="name prefix of the generated fragment entries")
    ap.add_argument("--exclude-lib", action="append", default=[],
                    help="library not to place (e.g. already placed or not linkable to IRAM)")
    args = ap.parse_args()

    stat, names, samples = parse_capture(args.capture)
    weights = {}
    for w in args.weight:
        k, v = w.split("=")
        weights[k] = float(v)
    if not samples:
        sys.exit("no samples in capture")
    syms = Finder(load_syms(args.elf))
    secs = Finder(load_map(args.map))
    pts, idle_pts = unmask_points(args.elf)
    print(stat)

    def info(a):
        s = syms.find(a)
        sec = secs.find(a)
        fn = s[2] if s else "?"
        if sec:
            return fn, sec
        return fn, (s[0] if s else a, s[1] if s else 0, "?", "rom" if region(a) == "rom" else "?", "")

    allc = sorted({k[0] for k in samples})
    cores = args.core if args.core else allc
    for core in cores:
        incore = (lambda cc: True) if core < 0 else (lambda cc: cc == core)
        # shares are of one core: with both cores, of the mean core
        tot = sum(c for (cc, a, t), c in samples.items() if incore(cc)) / (len(allc) if core < 0 else 1)
        sel = {k: c for k, c in samples.items() if incore(k[0]) and
               (not args.task or names.get(k[2], "?") in args.task)}
        n = sum(sel.values())
        title = "both cores (shares of one core)" if core < 0 else f"core {core}"
        print(f"\n===== {title}: {tot:.0f} samples per core; selection {n}" +
              (f" (tasks {args.task})" if args.task else ""))
        bytask = collections.Counter()
        for (cc, a, t), c in samples.items():
            if incore(cc):
                bytask[names.get(t, str(t)) + (f"/c{cc}" if core < 0 else "")] += c
        print("tasks: " + "  ".join(f"{k} {100.0 * v / tot:.1f}" for k, v in bytask.most_common()))
        byreg, bylib, byfn, blind, idle = collections.Counter(), collections.Counter(), collections.Counter(), 0, 0
        fninfo = {}
        percore = collections.defaultdict(collections.Counter)
        wfn = collections.Counter()
        bytaskblind = collections.Counter()
        for (cc, a, t), c in sel.items():
            fn, sec = info(a)
            r = region(a)
            byreg[r] += c
            bylib[(sec[3], r)] += c
            key = (fn, sec[2], sec[3], sec[4], r)
            byfn[key] += c
            percore[key][cc] += c
            wfn[key] += c * weights.get(names.get(t, ""), 1.0)
            fninfo[key] = sec
            if a in pts or fn == "_xtos_set_intlevel":
                blind += c
                bytaskblind[names.get(t, str(t))] += c
            if a in idle_pts:
                idle += c
        print("memory: " + "  ".join(f"{k} {100.0 * v / n:.1f}%" for k, v in byreg.most_common()))
        print(f"after an unmasking instruction (masked code shows up here): {100.0 * blind / n:.1f}%;"
              f" at waiti (idle): {100.0 * idle / n:.1f}%")
        print("  blind by task (share of the core): " +
              "  ".join(f"{k} {100.0 * v / tot:.1f}" for k, v in bytaskblind.most_common(8)))
        print("libraries (share of selection, memory):")
        for (lib, r), v in bylib.most_common(25):
            print(f"  {100.0 * v / n:6.2f}%  {r:5s} {lib}")
        print(f"functions (top {args.top}):")
        for key, v in byfn.most_common(args.top):
            fn, sname, lib, obj, r = key
            print(f"  {100.0 * v / n:6.2f}%  {r:5s} {fninfo[key][1]:6d}B {lib}:{obj} {fn}")
        # ranking of flash code by samples per byte
        rank = []
        for key, v in byfn.items():
            fn, sname, lib, obj, r = key
            size = fninfo[key][1]
            if r != "flash" or size == 0 or lib in args.exclude_lib or sname == "?":
                continue
            rank.append((wfn[key] / size, wfn[key] if weights else v, size, key))
        rank.sort(reverse=True)
        if weights:
            print("(weighted: shares below are estimated savings = samples x instruction-stall fraction)")
        print(f"ranking, flash code by samples per byte (cumulative bytes -> cumulative share of {title};"
              " [which core the samples came from]):")
        cb, cs = 0, 0
        for i, (spb, v, size, key) in enumerate(rank):
            cb += size
            cs += v
            if i < args.rank:
                pc = percore[key]
                who = " ".join(f"c{c}:{100.0 * pc[c] / max(1, sum(pc.values())):.0f}%" for c in sorted(pc))
                print(f"  {cb / 1024:7.1f}KB {100.0 * cs / tot:6.2f}%  +{100.0 * v / tot:5.2f}% {size:6d}B "
                      f"{key[2]}:{key[3]} {key[1]}  [{who}]")
        marks = [1, 2, 4, 8, 12, 16, 24, 32, 48, 64, 96, 128]
        cb, cs, out, mi = 0, 0, [], 0
        for spb, v, size, key in rank:
            cb += size
            cs += v
            while mi < len(marks) and cb >= marks[mi] * 1024:
                out.append(f"{marks[mi]}KB->{100.0 * cs / tot:.1f}%")
                mi += 1
        print("curve: " + "  ".join(out) + f"  all flash {cb / 1024:.0f}KB->{100.0 * cs / tot:.1f}%")

        if args.fragment and core == args.fragment_core:
            done = set()
            for fpath in args.exclude_sections_from:
                done |= {l.strip() for l in open(fpath) if l.strip().startswith(".text")}
            write_fragment(args.fragment, [r for r in rank if r[3][1] not in done], args.budget, args.tag,
                           selection=fragment_selection(args))


def fragment_selection(args):
    """The options that chose the fragment's entries, for its header."""
    out = [f"--fragment-core {args.fragment_core}", f"--budget {args.budget}", f"--tag {args.tag}"]
    out += [f"--exclude-lib {x}" for x in args.exclude_lib]
    out += [f"--exclude-sections-from {x}" for x in args.exclude_sections_from]
    out += [f"--weight {x}" for x in args.weight]
    return " ".join(out)


def write_fragment(path, rank, budget, prefix="sprof", selection=""):
    """Places the top of the ranking: one [sections] entry per exact input
    section name, mapped to IRAM for its object file."""
    chosen, used = [], 0
    for spb, v, size, key in rank:
        fn, sname, lib, obj, r = key
        if used + size > budget:
            continue
        if not re.fullmatch(r"[A-Za-z0-9_.]+", sname):
            print(f"fragment: skipped {lib}:{obj} {sname} (name the linker fragment grammar cannot express)")
            continue
        chosen.append((lib, obj, sname, size))
        used += size
    by = collections.defaultdict(list)
    for lib, obj, sname, size in chosen:
        by[(lib, obj)].append(sname)
    with open(path, "w") as f:
        f.write(f"# Generated by tools/sprof.py from a sampling profile: {len(chosen)} sections, {used} bytes.\n")
        f.write("# Regenerate after the code changes; names are exact input sections of the map.\n")
        if selection:
            f.write(f"# Selection: {selection}\n")
        f.write("\n")
        for i, ((lib, obj), snames) in enumerate(sorted(by.items())):
            tag = f"{prefix}_{i}"
            f.write(("\n" if i else "") + f"[sections:{tag}]\nentries:\n")
            for s in snames:
                lit = (s.replace(".text.", ".literal.", 1) if s.startswith(".text.") else
                       ".literal" if s == ".text" else None)
                f.write(f"    {s}\n")
                if lit:
                    f.write(f"    {lit}\n")
            f.write(f"\n[scheme:{tag}]\nentries:\n    {tag} -> iram0_text\n\n")
            o = obj.rsplit(".", 1)[0] if obj.endswith((".obj", ".o")) else obj
            o = o.rsplit(".", 1)[0] if o.endswith((".c", ".cpp", ".S")) else o
            f.write(f"[mapping:{tag}]\narchive: {lib}\nentries:\n    {o} ({tag})\n")
    print(f"fragment {path}: {len(chosen)} sections, {used} bytes")


if __name__ == "__main__":
    main()
