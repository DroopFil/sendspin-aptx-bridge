#!/usr/bin/env python3
"""faac.no_double: where FAAC's LC sources compute in double precision.

The chip computes double precision in software, so double arithmetic on
the frame path costs far more there than on the host. This scan lists,
per function, every use of the keyword double, every call of a
double-precision C library routine, every double constant of math.h
(M_PI and the like) and every floating literal without an f suffix (which
makes the expression around it double), and fails when such a use is
found in a function that is not on the allow-list below. A new release
that adds one fails here; the compiled check on the target's helper
routines is components/faac/check_symbols.cmake.

    faac_no_double.py <patched tree> <source>...
"""

import re
import sys

# Functions allowed to compute in double, with the reason.
ALLOWED = {
    # table generators, run once when the first encoder opens (patch 0002)
    "fft_init_tables": "table generator",
    "FilterBankTablesInit": "table generator",
    "QuantizeInit": "table generator",
    "kbd_window": "table generator (called by FilterBankTablesInit)",
    # constants of a fixed resolution: the compiler folds them (the
    # compiled check finds no double helper in tns.c)
    "quantize_coeffs": "constant expressions",
    # statistics build only (FAAC_STATS)
    "RateControlStatsPrint": "statistics",
    # once per frame: the intensity threshold is compared with M_SQRT2,
    # a double constant (one conversion and one comparison per frame)
    "AACstereo": "one comparison per frame",
}

LIBM_DOUBLE = ("sin", "cos", "tan", "asin", "acos", "atan", "atan2", "sinh", "cosh", "tanh", "exp", "exp2",
               "log", "log2", "log10", "pow", "sqrt", "cbrt", "hypot", "floor", "ceil", "round", "lround",
               "lrint", "rint", "trunc", "fabs", "fmod", "fmin", "fmax", "ldexp", "frexp", "modf")

RE_LIBM = re.compile(r"\b(" + "|".join(LIBM_DOUBLE) + r")\s*\(")
RE_DOUBLE = re.compile(r"\bdouble\b")
RE_MCONST = re.compile(r"\bM_(PI|PI_2|PI_4|1_PI|2_PI|SQRT2|SQRT1_2|E|LN2|LN10|LOG2E|LOG10E|PI_DOUBLE)\b")
RE_LITERAL = re.compile(r"(?<![\w.])(\d+\.\d*|\.\d+|\d+(?=[eE]))([eE][-+]?\d+)?(?![\w.])")
RE_FUNC = re.compile(r"^[A-Za-z_][\w \t\*]*?\b([A-Za-z_]\w*)\s*\([^;]*$")


def strip(text):
    """Comments, strings and preprocessor lines removed; lines kept."""
    text = re.sub(r"/\*.*?\*/", lambda m: "\n" * m.group(0).count("\n"), text, flags=re.S)
    text = re.sub(r"//[^\n]*", "", text)
    text = re.sub(r'"(\\.|[^"\\])*"', '""', text)
    text = re.sub(r"'(\\.|[^'\\])*'", "''", text)
    out = []
    cont = False
    for line in text.split("\n"):
        pre = cont or line.lstrip().startswith("#")
        cont = pre and line.rstrip().endswith("\\")
        out.append("" if pre else line)
    return out


def scan(path):
    """(function, line number, what) for each use; function None outside."""
    found = []
    depth = 0
    func = None
    pending = None
    for no, line in enumerate(strip(open(path, encoding="utf-8").read()), 1):
        if depth == 0:
            m = RE_FUNC.match(line)
            if m and m.group(1) not in ("if", "for", "while", "switch", "return", "sizeof"):
                pending = m.group(1)
        hits = []
        hits += ["double" for _ in RE_DOUBLE.finditer(line)]
        hits += [m.group(1) + "()" for m in RE_LIBM.finditer(line)]
        hits += [m.group(0) for m in RE_MCONST.finditer(line)]
        for m in RE_LITERAL.finditer(line):
            after = line[m.end():m.end() + 1]
            if after not in ("f", "F"):
                hits.append("literal " + m.group(0))
        for c in line:
            if c == "{":
                if depth == 0:
                    func = pending
                depth += 1
            elif c == "}":
                depth -= 1
                if depth == 0:
                    func = None
                    pending = None
        owner = func if depth > 0 else None
        for h in hits:
            found.append((owner, no, h))
    return found


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return 2
    root = sys.argv[1]
    bad = 0
    allowed = 0
    seen = set()
    for src in sys.argv[2:]:
        for func, no, what in scan(f"{root}/{src}"):
            if func is None:
                continue  # declarations and initialisers: no code runs
            if func in ALLOWED:
                allowed += 1
                seen.add(func)
                continue
            print(f"{src}:{no}: {func}: {what}")
            bad += 1
    print(f"{allowed} uses in allowed functions ({', '.join(sorted(ALLOWED))})")
    stale = sorted(set(ALLOWED) - seen)
    if stale:
        # an entry without a use would hide a later addition
        print(f"allow-list entries without a use: {', '.join(stale)}")
        bad += len(stale)
    if bad:
        print(f"{bad} uses of double precision outside the allow-list")
        return 1
    print("no double precision outside the allow-list")
    return 0


if __name__ == "__main__":
    sys.exit(main())
