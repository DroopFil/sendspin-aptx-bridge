#!/usr/bin/env python3
"""Check that every entry of this repository's linker fragments matches something in the link.

    tools/fragment_check.py --map MAP --sdkconfig SDKCONFIG FRAGMENT...
    tools/fragment_check.py --map MAP --sdkconfig SDKCONFIG \
        --fragments-list LIST --under DIR [--under DIR...]

A linker fragment places code or data by naming an archive, an object file
in it, a function or variable, or exact input sections. An entry whose name
matches nothing places nothing, and the linker and ESP-IDF's ldgen accept
it silently: a renamed or moved function, an object file whose name changed
with its source file, or a function the compiler now inlines into its
caller leaves the code in flash, where every call pays the cache, while the
fragment still reads as if it were placed. The check reads the fragments in
force (their `if NAME = VALUE:` conditions evaluated against the sdkconfig)
and the link map, and requires:

  - every archive a mapping names is in the link;
  - every object a mapping names is a member of that archive in the link
    (included or discarded);
  - for `object:symbol`, the object has an input section ending in
    `.symbol`;
  - for a scheme of these fragments that names exact input sections, every
    section (with its `.literal` twin, either one) is an input section of
    an object mapped to that scheme, and every such object has at least one
    of them.

`--fragments-list` is ESP-IDF's list of the build's fragment files
(build/ldgen_fragments); only those under a `--under` directory are read.
`--absent ARCHIVE:OBJECT[:SYMBOL]` (shell patterns allowed) names an entry
that matches nothing in this configuration on purpose: a component that
leaves a source file or a table out of some configurations says so in its
own CMakeLists.txt (build property BOARD_FRAGMENT_ABSENT). Exit status 1 names every entry that matches nothing. Imports nothing from
ESP-IDF.
"""

import argparse
import fnmatch
import os
import re
import sys
from collections import defaultdict

_MEMBER = re.compile(r"(?:^|[/\\])(lib[^/\\()]+\.a)\(([^()]+)\)\s*$")
_SECTION_ONLY = re.compile(r"^ (\.\S+)\s*$")
_SECTION_FULL = re.compile(r"^ (\.\S+)\s+0x[0-9a-fA-F]+\s+0x[0-9a-fA-F]+\s+(\S.*)$")
_DETAIL = re.compile(r"^\s+0x[0-9a-fA-F]+\s+0x[0-9a-fA-F]+\s+(\S.*)$")
_COND = re.compile(r"^(if|elif)\s+([A-Za-z0-9_]+)\s*(=|!=)\s*(\S+)\s*:$")
_ENTRY = re.compile(r"^([^\s:()]+)(?::([^\s()]+))?\s*\(([^()\s]+)\)$")


class LinkMap:
    """Archives, members and the input sections of each member, from a GNU ld map."""

    def __init__(self, lines):
        self.members = defaultdict(set)    # archive -> member file names
        self.sections = defaultdict(set)   # (archive, member) -> input section names
        pending = None
        for line in lines:
            line = line.rstrip("\n")
            m = _SECTION_FULL.match(line)
            if m:
                self._add(m.group(1), m.group(2))
                pending = None
                continue
            m = _SECTION_ONLY.match(line)
            if m:
                pending = m.group(1)
                continue
            if pending is not None:
                m = _DETAIL.match(line)
                if m:
                    self._add(pending, m.group(1))
                pending = None
                continue
            m = _MEMBER.search(line)
            if m and not line.startswith(" "):
                self.members[m.group(1)].add(m.group(2))

    def _add(self, section, where):
        m = _MEMBER.search(where)
        if m is None:
            return
        self.members[m.group(1)].add(m.group(2))
        self.sections[(m.group(1), m.group(2))].add(section)

    def objects(self, archive, obj):
        """Members of `archive` that the fragment name `obj` stands for (as ldgen matches them)."""
        names = self.members.get(archive, set())
        if obj == "*":
            return sorted(names)
        out = set()
        for pat in (obj + ".*.o", obj + ".o", obj + ".*.obj", obj + ".obj"):
            out.update(fnmatch.filter(names, pat))
        return sorted(out)


def read_sdkconfig(lines):
    """CONFIG_ values without the prefix; unset options are absent (ldgen treats them as n)."""
    cfg = {}
    for line in lines:
        line = line.strip()
        m = re.match(r"^CONFIG_([A-Za-z0-9_]+)=(.*)$", line)
        if m:
            cfg[m.group(1)] = m.group(2).strip('"')
    return cfg


def _cond_true(cfg, name, op, value):
    have = cfg.get(name, "n")
    return (have == value) if op == "=" else (have != value)


class Fragments:
    """Sections, schemes and the mapping entries in force of a set of fragment files."""

    def __init__(self):
        self.sections = {}     # name -> [section names]
        self.schemes = {}      # name -> [sections fragment names]
        self.entries = []      # (where, mapping, archive, obj, symbol, scheme)
        self.problems = []

    def parse(self, path, text, cfg):
        kind = name = archive = None
        in_entries = False
        # condition stack: (indent of the if line, any branch taken, this branch active)
        stack = []
        for no, raw in enumerate(text.splitlines(), 1):
            where = f"{os.path.basename(path)}:{no}"
            line = raw.split("#", 1)[0].rstrip()
            if not line.strip():
                continue
            m = re.match(r"^\[(sections|scheme|mapping):([A-Za-z0-9_]+)\]$", line.strip())
            if m:
                kind, name, archive, in_entries, stack = m.group(1), m.group(2), None, False, []
                if kind == "sections":
                    self.sections[name] = []
                elif kind == "scheme":
                    self.schemes[name] = []
                continue
            body = line.strip()
            indent = len(line) - len(line.lstrip())
            if kind is None:
                self.problems.append(f"{where}: text outside a fragment: {body}")
                continue
            if indent == 0:
                if body.startswith("archive:"):
                    archive = body.split(":", 1)[1].strip()
                elif body == "entries:":
                    in_entries = True
                else:
                    self.problems.append(f"{where}: not understood: {body}")
                continue
            if not in_entries:
                self.problems.append(f"{where}: entry before 'entries:': {body}")
                continue
            while stack and indent <= stack[-1][0] and not (indent == stack[-1][0] and
                                                             (body.startswith("elif") or body == "else:")):
                stack.pop()
            m = _COND.match(body)
            if m or body == "else:":
                if body == "else:" or m.group(1) == "elif":
                    if not stack or stack[-1][0] != indent:
                        self.problems.append(f"{where}: {body.split()[0]} without if")
                        continue
                    ind, taken, _ = stack.pop()
                    active = not taken and (body == "else:" or _cond_true(cfg, m.group(2), m.group(3), m.group(4)))
                    stack.append((ind, taken or active, active))
                else:
                    active = _cond_true(cfg, m.group(2), m.group(3), m.group(4))
                    stack.append((indent, active, active))
                continue
            if body.startswith(("if ", "elif ")):
                self.problems.append(f"{where}: condition not understood: {body}")
                continue
            if not all(s[2] for s in stack):
                continue
            if kind == "sections":
                self.sections[name].append(body)
            elif kind == "scheme":
                sm = re.match(r"^([A-Za-z0-9_]+)\s*->\s*([A-Za-z0-9_]+)$", body)
                if sm is None:
                    self.problems.append(f"{where}: scheme entry not understood: {body}")
                else:
                    self.schemes[name].append(sm.group(1))
            else:
                em = _ENTRY.match(body)
                if em is None or archive is None:
                    self.problems.append(f"{where}: mapping entry not understood: {body}")
                else:
                    self.entries.append((where, name, archive, em.group(1), em.group(2), em.group(3)))


def _groups(names):
    """Exact section names grouped by what follows their first part (.text.f and .literal.f together)."""
    g = defaultdict(list)
    for n in names:
        rest = n[1:].split(".", 1)
        g[rest[1] if len(rest) > 1 else ""].append(n)
    return g


def check(link, frags, absent=()):
    """Problems (list of text): fragment entries that match nothing in `link`.

    `absent`: "archive:object[:symbol]" patterns of entries allowed to match nothing.
    """
    problems = list(frags.problems)
    by_scheme = defaultdict(list)   # scheme -> [(where, archive, members)]
    for where, mapping, archive, obj, symbol, scheme in frags.entries:
        name = f"{archive}:{obj}" + (f":{symbol}" if symbol else "")
        if any(fnmatch.fnmatchcase(name, a) for a in absent):
            continue
        label = f"{where} [mapping:{mapping}] {name}"
        if archive not in link.members:
            problems.append(f"{label}: archive not in the link")
            continue
        objs = link.objects(archive, obj)
        if not objs:
            problems.append(f"{label}: no such object in {archive}")
            continue
        if symbol:
            if not any(s.endswith("." + symbol) for o in objs for s in link.sections[(archive, o)]):
                problems.append(f"{label}: no input section of {symbol} in {', '.join(objs)}")
            continue
        by_scheme[scheme].append((label, archive, objs))
    for scheme, users in sorted(by_scheme.items()):
        if scheme not in frags.schemes:
            continue   # one of ESP-IDF's schemes (noflash, extram_bss, ...): sections by pattern
        exact = [s for sec in frags.schemes[scheme] for s in frags.sections.get(sec, [])
                 if not any(ch in s for ch in "*+?[")]
        if not exact:
            continue
        groups = _groups(exact)
        found = set()
        for label, archive, objs in users:
            have = set().union(*(link.sections[(archive, o)] for o in objs))
            hit = {k for k, names in groups.items() if have.intersection(names)}
            if not hit:
                problems.append(f"{label}: none of the sections of scheme {scheme} is in {', '.join(objs)}")
            found |= hit
        for key in sorted(set(groups) - found):
            problems.append(f"scheme {scheme}: {' / '.join(groups[key])} is in none of its objects")
    return problems


def _read(path):
    with open(path, encoding="utf-8", errors="replace") as f:
        return f.read()


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--map", required=True, help="the link map")
    ap.add_argument("--sdkconfig", required=True, help="the build's sdkconfig (for the fragments' conditions)")
    ap.add_argument("--fragments-list", help="ESP-IDF's list of fragment files of the build, one per line")
    ap.add_argument("--under", action="append", default=[], help="with --fragments-list: check only files here")
    ap.add_argument("--absent", action="append", default=[],
                    help="ARCHIVE:OBJECT[:SYMBOL] pattern of an entry this configuration leaves without a match")
    ap.add_argument("fragments", nargs="*", help="fragment files")
    a = ap.parse_args(argv)
    paths = list(a.fragments)
    if a.fragments_list:
        roots = [os.path.abspath(d) + os.sep for d in a.under]
        for p in _read(a.fragments_list).splitlines():
            p = p.strip()
            if p and (not roots or any(os.path.abspath(p).startswith(r) for r in roots)):
                paths.append(p)
    cfg = read_sdkconfig(_read(a.sdkconfig).splitlines())
    frags = Fragments()
    for p in paths:
        frags.parse(p, _read(p), cfg)
    link = LinkMap(_read(a.map).splitlines())
    problems = check(link, frags, a.absent)
    for p in problems:
        print("fragment_check: " + p, file=sys.stderr)
    if not problems:
        print(f"fragment_check: {len(frags.entries)} entries of {len(paths)} fragment files match the link")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
