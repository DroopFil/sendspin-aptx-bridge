#!/usr/bin/env python3
"""Check that every use of a wrapped symbol in a linked image goes through its wrapper.

    tools/wrap_check.py --objdump OBJDUMP ELF SYMBOL...
    tools/wrap_check.py --disassembly FILE SYMBOL...

The linker's --wrap=SYMBOL sends the references of other object files to
__wrap_SYMBOL; a reference from the object file that defines SYMBOL, or one
made before the option was in force, still reaches the original. For each
SYMBOL the disassembly of the image (objdump -d) must show:

  - a function __wrap_SYMBOL;
  - at least one reference to __wrap_SYMBOL from another function (the
    library's call site, direct or through a loaded address);
  - no reference to SYMBOL itself from any function other than SYMBOL and
    __wrap_SYMBOL (the wrapper calls the original).

A reference is a <SYMBOL> or <SYMBOL+offset> in an instruction's operands;
for a literal load only the loaded value "(address <SYMBOL>)" counts, not
the label of the place the literal sits at. Exit status 1
names every reference that bypasses a wrapper. Imports nothing from ESP-IDF.
"""

import argparse
import re
import subprocess
import sys

_FUNC = re.compile(r"^([0-9a-fA-F]+) <([^>]+)>:\s*$")
_REF = re.compile(r"<([A-Za-z_.$][\w.$]*)(?:\+0x[0-9a-fA-F]+)?>")
_LITERAL = re.compile(r"\(([0-9a-fA-F]+ <[^>]+>)\)\s*$")


def references(lines):
    """Yield (function, referenced symbol, line) for every symbol reference in an instruction."""
    func = None
    for line in lines:
        line = line.rstrip("\n")
        m = _FUNC.match(line)
        if m:
            func = m.group(2)
            continue
        if func is None or ":" not in line:
            continue
        operands = line.split(":", 1)[1]
        if "l32r" in operands:
            # "l32r aN, <literal's place> (value <symbol>)": the place is only
            # where the literal sits (labelled by whatever function precedes
            # it); the value is what the code uses.
            m = _LITERAL.search(operands)
            if m is None:
                continue
            operands = m.group(1)
        for r in _REF.finditer(operands):
            yield func, r.group(1), line.strip()


def check(lines, symbols):
    """Problems (list of text) of the disassembly `lines` for the wrapped `symbols`."""
    lines = list(lines)
    funcs = {m.group(2) for m in map(_FUNC.match, lines) if m}
    refs = list(references(lines))
    problems = []
    for sym in symbols:
        wrap = "__wrap_" + sym
        if wrap not in funcs:
            problems.append(f"{wrap}: no such function in the image (the wrap is not linked in)")
            continue
        callers = [f for f, r, _ in refs if r == wrap and f != wrap]
        if not callers:
            problems.append(f"{wrap}: not referenced by any other function (the library does not reach it)")
        for f, r, text in refs:
            if r == sym and f not in (sym, wrap):
                problems.append(f"{sym}: referenced from {f}, bypassing {wrap}: {text}")
    return problems


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    src = ap.add_mutually_exclusive_group(required=True)
    src.add_argument("--objdump", help="objdump program; the image is the first positional argument")
    src.add_argument("--disassembly", help="a saved objdump -d output instead of an image")
    ap.add_argument("args", nargs="+", help="[ELF] SYMBOL...")
    a = ap.parse_args(argv)
    if a.objdump:
        if len(a.args) < 2:
            ap.error("an image and at least one symbol are needed")
        elf, symbols = a.args[0], a.args[1:]
        out = subprocess.run([a.objdump, "-d", elf], check=True, capture_output=True, text=True).stdout
        lines = out.splitlines()
    else:
        symbols = a.args
        with open(a.disassembly, encoding="utf-8", errors="replace") as f:
            lines = f.read().splitlines()
    problems = check(lines, symbols)
    for p in problems:
        print("wrap_check: " + p, file=sys.stderr)
    if not problems:
        print("wrap_check: every use of " + ", ".join(symbols) + " goes through its wrapper")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
