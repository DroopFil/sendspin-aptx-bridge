#!/usr/bin/env python3
"""Replay console captures through the coexistence policy.

    tools/coex_replay.py [options] CAPTURE [CAPTURE...]

Captures of a build with the policy carry CXT lines (one sample per second)
and CXE lines (events); they are passed to the host binary as they are.
Captures of a build without the policy that prints DIAG and STATS lines
instead (taken with tools/session.sh or tools/monitor.sh) are converted
first: each DIAG period (about ten seconds) is spread evenly
over its seconds, time-sync messages without a reply and losses of sync are
placed at their own log times, and a time-sync burst is taken to complete
two seconds after the first unanswered message of a group, otherwise every
nine seconds.

The host binary (test/host/coex_policy/coex_replay, built by the host test
suite) runs the policy on the samples and prints per second the class it
judged and the rule it applied. With --follow (the default for converted
captures) the table recorded in the capture is held in place of the
policy's decision, so that the classes are judged on the table the run
had. Without it the policy decides on the samples, which is meaningful
only for captures of a build with the policy.

Output: per recorded table (own window N/pct or stock), the seconds judged
in each Wi-Fi class, the seconds with Bluetooth short, and the rules the
policy applied (with *, counted only); --lines adds the binary's per-second
lines.

A capture of a build with the policy that begins inside a running stream
(the trace was switched on after the stream's start, or the capture is the
second of a run) is replayed from the state its first status line (CX)
shows: the stream is started and put into that state and level, with the
capacity the line shows; what the stream measured before is not known. A
capture without such a line cannot be placed and is replayed from idle,
which the output says. --chain takes the captures as one run, in the order
given: the repeated configuration lines of `coex trace on` are dropped
within one boot, and a gap between two captures starts a new base for the
per-second differences.

Per input the output also lists the level changes of the replay and the
rules the board applied (from the CXT lines), with their times.

Options: --replay BIN (default: $COEX_REPLAY, else build-host/coex_policy/
coex_replay of the repository), --emit (print the converted input only),
--no-follow, --chain, --dtim D (default 2), --wnd OCTETS (receive window of
the run's build, default 98304), --pus LIST (LDAC packet intervals per
level, default 5333,8000,10667,13333,16000), --best L (best level allowed,
default 0), --rec-c10 C (a record of the link capacity, tenths per second),
--nominal MS (pipe depth, default 200), --lines.

Plain Python 3; no ESP-IDF needed.
"""

import argparse
import os
import re
import subprocess
import sys

LOG_RE = re.compile(r"\b([IWE]) \((\d+)\) ([\w.]+): (.*)$")
DEFAULT_PUS = "5333,8000,10667,13333,16000"
MAX_PERIOD_MS = 30000
# Own tables the policy can hold (periods and shares of its table image).
N_MAX, PCT_MIN, PCT_MAX = 4, 5, 60


def kv(rest):
    out = {}
    for tok in rest.split():
        if "=" in tok:
            k, v = tok.split("=", 1)
            out[k] = v
    return out


def num(s, default=0):
    m = re.match(r"-?\d+", s or "")
    return int(m.group(0)) if m else default


def table_of(ctl):
    """Own table recorded by the ctl line: (n, pct), or None for stock."""
    w = ctl.get("win", "off")
    if w != "off":
        parts = w.split("/")
        if len(parts) >= 2:
            return (num(parts[0]), num(parts[1]))
    s = ctl.get("share", "off")
    if s != "off":
        parts = s.split("/")
        if len(parts) >= 2:
            return (1, num(parts[0]))
    return None


def parse_capture(lines):
    """Segments of a diag capture: lists of events in log time order.

    Every event is (ms, kind, data): kind 'diag' (data: dict of DIAG kinds of
    one period, with 'dt' in ms), 'stats' (STATS key/values), 'unans',
    'lost', 'regained'. A log time going back starts a new segment (the
    device restarted)."""
    segs = [[]]
    last_ms = None
    blocks = {}
    for raw in lines:
        m = LOG_RE.search(raw.rstrip("\n"))
        if not m:
            continue
        lvl, ms, tag, rest = m.group(1), int(m.group(2)), m.group(3), m.group(4)
        if last_ms is not None and ms + 1000 < last_ms:
            segs.append([])
            blocks = {}
        last_ms = ms
        seg = segs[-1]
        if rest.startswith("DIAG "):
            parts = rest[5:].split(None, 1)
            if not parts:
                continue
            kind = parts[0]
            d = kv(parts[1] if len(parts) > 1 else "")
            if "t" not in d:
                continue
            key = d["t"]
            if key not in blocks:
                blocks[key] = {"ms": ms}
                seg.append((ms, "diag", blocks[key]))
            blocks[key][kind] = d
            blocks[key]["ms"] = max(blocks[key]["ms"], ms)
        elif rest.startswith("STATS "):
            seg.append((ms, "stats", kv(rest[6:])))
        elif lvl == "W" and "got no reply" in rest and "Time message" in rest:
            seg.append((ms, "unans", None))
        elif "Lost sync" in rest:
            seg.append((ms, "lost", None))
        elif "Regained sync" in rest:
            seg.append((ms, "regained", None))
    out = []
    for seg in segs:
        # A block whose period is much longer than the statistics period is
        # the since-boot dump at the start of a capture, not a period.
        seg = [e for e in seg if e[1] != "diag" or ("wrx" in e[2] and num(e[2]["wrx"].get("dt")) <= MAX_PERIOD_MS)]
        seg.sort(key=lambda e: e[0])
        if any(e[1] == "diag" for e in seg):
            out.append(seg)
    return out


class Spread:
    """Spreads a period's count evenly over its seconds, whole numbers."""

    def __init__(self):
        self.acc = 0.0

    def take(self, per_sec):
        self.acc += per_sec
        n = int(self.acc)
        self.acc -= n
        return n


def interp(points, t):
    """Linear interpolation of (ms, value) points; clamps at the ends."""
    if not points:
        return 0
    if t <= points[0][0]:
        return points[0][1]
    for (t0, v0), (t1, v1) in zip(points, points[1:]):
        if t0 <= t <= t1:
            return v0 if t1 == t0 else v0 + (v1 - v0) * (t - t0) / (t1 - t0)
    return points[-1][1]


def convert(seg, a):
    """CXE/CXT lines and the recorded table per sample time for one segment."""
    diags = [e for e in seg if e[1] == "diag"]
    stats = [e for e in seg if e[1] == "stats"]
    pk = [(e[0], num(e[2].get("pkts"))) for e in stats if "pkts" in e[2]]
    qf = [(e[0], num(e[2].get("qfull"))) for e in stats if "qfull" in e[2]]
    unans = sorted(e[0] for e in seg if e[1] == "unans")
    lost = sorted(e[0] for e in seg if e[1] == "lost")
    regained = sorted(e[0] for e in seg if e[1] == "regained")

    first = diags[0][2]
    start_ms = first["ms"] - num(first["wrx"].get("dt"), 10000)
    end_ms = diags[-1][2]["ms"]
    bi = num(first.get("ctl", {}).get("bi"), 102400) or 102400

    t0 = max(start_ms - 10000, 0)
    lines = [f"CXE t={t0} ev=cfg mss=1440 wnd={a.wnd} table=1 lead=1",
             f"CXE t={t0} ev=wifi_up bi={bi} dtim={a.dtim}"]
    tables = {}
    cum = dict(win=0, sat=0, oct=0, rep=0, pu=0, bu=0, un=0, ls=0)
    sp = {k: Spread() for k in ("win", "sat", "oct", "rep", "pu")}
    streaming = False
    held = "unset"
    synced = True
    group_end = None
    next_burst = start_ms + 9000
    ui = li = ri = 0
    bi_idx = 0
    t = start_ms
    while t + 1000 <= end_ms:
        t += 1000
        while bi_idx + 1 < len(diags) and diags[bi_idx][2]["ms"] < t:
            bi_idx += 1
        blk = diags[bi_idx][2]
        dt = max(num(blk["wrx"].get("dt"), 10000), 1)
        f = 1000.0 / dt
        w = blk.get("wrx", {})
        tc = blk.get("tcp", {})
        ld = blk.get("lead", {})
        cum["win"] += sp["win"].take(num(w.get("win")) * f)
        cum["sat"] += sp["sat"].take(num(w.get("sat")) * f)
        cum["oct"] += sp["oct"].take(num(tc.get("oct")) * f)
        rep = num((tc.get("retx") or "0").split("/")[0]) + num((tc.get("holes") or "0").split("/")[0])
        cum["rep"] += sp["rep"].take(rep * f)
        cum["pu"] += sp["pu"].take(num(ld.get("under")) * f)
        fill = (ld.get("fill") or "0/0/0").split("/")
        fmin, fmean = num(fill[0]), num(fill[1] if len(fill) > 1 else "0")
        # The period's minimum in its middle second, its mean elsewhere.
        mid = blk["ms"] - dt // 2
        min_fill = fmin if t - 1000 <= mid < t else fmean
        # Time-sync messages and sync state at their own times.
        n_un = 0
        while ui < len(unans) and unans[ui] < t:
            if group_end is None:
                group_end = unans[ui] + 2000
            n_un += 1
            ui += 1
        cum["un"] += n_un
        while li < len(lost) and lost[li] < t:
            cum["ls"] += 1
            synced = False
            li += 1
        while ri < len(regained) and regained[ri] < t:
            synced = True
            ri += 1
        burst = False
        if group_end is not None and t >= group_end:
            burst, group_end, next_burst = True, None, t + 9000
        elif group_end is None and t >= next_burst:
            burst, next_burst = True, t + 9000
        if burst:
            cum["bu"] += 1
        # Bluetooth side from the STATS counters.
        st_now = None
        for e in stats:
            if e[0] <= t:
                st_now = e[2]
        is_stream = st_now is not None and st_now.get("st") == "streaming" and \
            st_now.get("codec", "").lower().startswith("ldac")
        if is_stream and not streaming:
            lines.append(f"CXE t={t - 1} ev=start role=0 levels=1 best={a.best} worst=4 pus={a.pus} "
                         f"slots=6 rate=48000 src=0" + (f" rec_c10={a.rec_c10} rec_exact=1" if a.rec_c10 else ""))
            streaming = True
            held = "unset"
        elif not is_stream and streaming:
            lines.append(f"CXE t={t - 1} ev=stop")
            streaming = False
        tbl = table_of(blk.get("ctl", {}))
        if a.follow and streaming and tbl != held:
            # A table outside the policy's range is observed with the policy
            # set to stock: classified, no rule.
            if tbl is None or not (1 <= tbl[0] <= N_MAX and PCT_MIN <= tbl[1] <= PCT_MAX):
                lines.append(f"CXE t={t - 1} ev=hold n=0")
                lines.append(f"CXE t={t - 1} ev=stock v=on")
            else:
                lines.append(f"CXE t={t - 1} ev=stock v=off")
                lines.append(f"CXE t={t - 1} ev=hold n={tbl[0]} pct={tbl[1]} s=36000")
            held = tbl
        pkts = int(interp(pk, t))
        refused = int(interp(qf, t))
        lines.append(f"CXT t={t} pk={pkts} sf={refused} tq=0 md=0 pmin={min_fill} pnom={a.nominal} "
                     f"pu={cum['pu']} ss={1 if is_stream else 0} sy={1 if synced else 0} bu={cum['bu']} "
                     f"un={cum['un']} ls={cum['ls']} sc=2 sb=24 sr=48000 acl=1 win={cum['win']} sat={cum['sat']} "
                     f"oct={cum['oct']} rep={cum['rep']} bn=0 bf=0 bfr=0 bus=0 rst=0 lot=0")
        tables[t] = "stock" if tbl is None else f"{tbl[0]}/{tbl[1]}"
    if streaming:
        lines.append(f"CXE t={t} ev=stop")
    return lines, tables


LEVELS = ["HQ", "SQ", "Q0", "Q1", "MQ"]
REASONS = ["-", "mtu", "role", "link", "wifi", "settle", "hold", "busy", "guard", "off", "drops"]
CAPK = {"~": 0, "^": 1, "x": 2}


def assume_line(t, cx, link, a):
    """The replay's `assume` event from a CX status line (its key/values)."""
    st = cx.get("st", "stock")
    w = cx.get("w", "0/0ms").split("/")
    lim = cx.get("lim", "-/-").split("/")
    level = LEVELS.index(lim[0]) if lim[0] in LEVELS else a.best
    reason = REASONS.index(lim[1]) if len(lim) > 1 and lim[1] in REASONS else 0
    cap = cx.get("cap", "")
    capk = CAPK.get(cap[-1:], 0)
    c10 = num(cap) * 10
    if link is None:
        link = (f"role=0 levels=1 best={a.best} worst=4 pus={a.pus} slots=6 rate=48000 src=0")
    return (f"CXE t={t} ev=assume st={st} n={num(cx.get('n'))} pct={num(w[0])} fl={num(cx.get('fl'))} "
            f"mx={num(cx.get('mx'))} level={level} reason={reason} c10={c10} capk={capk} {link}")


# A console reply with the status text: "coex=window/3/12 ldac=HQ" or
# "coex=stock ldac=SQ(settle)".
STATUS_RE = re.compile(r"coex=(\w+)(?:/(\d+)/(\d+))?(?:\(\w+\))? ldac=(\w\w)(?:\((\w+)\))?")


def state_at(seq, i, st):
    """Key/values of the stream state at seq[i] (a CXT line of state st): the
    first CX line of the same state with no rule applied between, else the
    last status reply before it or the first after it with that state."""
    for ln in seq[i:]:
        if "CXT " in ln:
            r = kv(ln[ln.find("CXT "):]).get("rule", "-")
            if r != "-" and not r.endswith("*"):
                break
        if " CX " in ln and "st=" in ln:
            cx = kv(ln[ln.find(" CX ") + 4:])
            if cx.get("st") == st:
                return cx
            break
    near = [ln for ln in seq[max(0, i - 20):i + 20] if STATUS_RE.search(ln) and "CXT " not in ln]
    for ln in near:
        m = STATUS_RE.search(ln)
        if m.group(1) != st:
            continue
        cx = {"st": st, "lim": f"{m.group(4)}/{m.group(5) or '-'}"}
        if m.group(2):
            cx["n"], cx["w"] = m.group(2), f"{m.group(3)}/0ms"
        return cx
    return None


def link_fields(text):
    """The link part of a CXE start or plan line."""
    d = kv(text)
    keys = ("role", "levels", "best", "worst", "pus", "slots", "oct", "rate", "src")
    return " ".join(f"{k}={d[k]}" for k in keys if k in d)


def native_input(raws, a):
    """Input lines of the host binary from captures of a build with the
    policy (one capture, or several of one run with --chain), the rules the
    board applied, and a note when the stream state could not be placed."""
    seq = []
    for raw in raws:
        seq += [ln.rstrip("\n") for ln in raw
                if "CXT " in ln or "CXE " in ln or " CX " in ln or STATUS_RE.search(ln)]
    out, board, notes = [], [], []
    known = False          # the replay's stream state follows the capture's
    last_t = None
    have_cfg = False
    dropped_cfg_t = None
    cfg_front_t = None
    link = None
    for i, ln in enumerate(seq):
        if "CXE " in ln:
            text = ln[ln.find("CXE "):]
            d = kv(text)
            t = num(d.get("t"))
            ev = d.get("ev", "")
            if last_t is not None and t + 1000 < last_t:
                # The board restarted: a new boot, nothing carries over.
                have_cfg = False
                known = False
            # `coex trace on` repeats the configuration and the association
            # (same time stamp); within one boot they are not new events.
            if ev == "cfg" and have_cfg:
                dropped_cfg_t = t
                continue
            if ev == "wifi_up" and dropped_cfg_t == t:
                continue
            if ev in ("start", "plan"):
                link = link_fields(text)
            if ev in ("start", "stop"):
                known = True
            if ev == "cfg" and not have_cfg:
                have_cfg = True
                # Trace lines of a trace switched on earlier may come first:
                # the configuration goes before them (it initialises the
                # replay), with its association line.
                front = len([x for x in out if " ev=cfg" in x or " ev=wifi_up" in x])
                if any("CXT " in x or "ev=assume" in x for x in out[front:]):
                    out.insert(front, text)
                    cfg_front_t = t
                    continue
            if ev == "wifi_up" and cfg_front_t == t:
                out.insert(len([x for x in out if " ev=cfg" in x or " ev=wifi_up" in x]), text)
                continue
            out.append(text)
            continue
        if " CX " in ln or "CXT " not in ln:
            continue
        text = ln[ln.find("CXT "):]
        d = kv(text)
        t = num(d.get("t"))
        if last_t is not None and t + 1000 < last_t:
            have_cfg = False
            known = False
        st = d.get("st", "idle")
        if not known:
            if st in ("idle", "off"):
                known = True
            else:
                cx = state_at(seq, i, st)
                if cx is None:
                    notes.append(f"begins inside a stream (t={t}) and shows its state nowhere (no CX line, no "
                                 "status reply): it cannot be placed; replayed from idle")
                else:
                    out.append(assume_line(t - 1, cx, link, a))
                    shown = " ".join(f"{k}={cx[k]}" for k in ("st", "n", "w", "lim", "cap") if k in cx)
                    notes.append(f"begins inside a stream (t={t}): replayed from the state the capture shows "
                                 f"({shown}; best level {a.best} unless a start or plan line says otherwise)")
                known = True
        r = d.get("rule", "-")
        if r != "-" and not r.endswith("*"):
            board.append((t, r))
        out.append(text)
        last_t = t
    return out, board, notes


def level_report(label, out_lines, board):
    """Level changes of the replay and the board's applied rules."""
    changes = []
    last = None
    for ln in out_lines:
        d = kv(ln)
        if "lvl" not in d or "t" not in d:
            continue
        lv = num(d["lvl"])
        if last is not None and lv != last and d.get("st") not in ("idle",):
            changes.append(f"{num(d['t']) // 1000}:{LEVELS[last] if last < 5 else last}->"
                           f"{LEVELS[lv] if lv < 5 else lv}({d.get('rule', '-')})")
        if d.get("st") != "idle":
            last = lv
    rep = " ".join(changes) or "none"
    brd = " ".join(f"{t // 1000}:{r}" for t, r in board) or "none"
    return [f"{label}: replay level changes: {rep}", f"{label}: board rules applied: {brd}"]


def find_replay(arg):
    if arg:
        return arg
    if os.environ.get("COEX_REPLAY"):
        return os.environ["COEX_REPLAY"]
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    return os.path.join(root, "build-host", "coex_policy", "coex_replay")


def run_replay(binary, lines):
    p = subprocess.run([binary], input="\n".join(lines) + "\n", capture_output=True, text=True, check=True)
    return p.stdout.splitlines()


def summarise(name, out_lines, tables):
    """Rows per recorded table: seconds by class, Bluetooth short, rules."""
    groups = {}
    order = []
    for ln in out_lines:
        d = kv(ln)
        if "wifi" not in d or "t" not in d:
            continue
        t = int(d["t"])
        tbl = tables.get(t, d.get("tbl", "-")) if tables else d.get("tbl", "-")
        if tbl not in groups:
            groups[tbl] = {"n": 0, "cls": {}, "short": 0, "lossy": 0, "rules": {}, "first": {}}
            order.append(tbl)
        g = groups[tbl]
        g["n"] += 1
        g["cls"][d["wifi"]] = g["cls"].get(d["wifi"], 0) + 1
        g["short"] += d.get("bt") == "short"
        g["lossy"] += d.get("lossy") == "1"
        r = d.get("rule", "-")
        if r != "-":
            g["rules"][r] = g["rules"].get(r, 0) + 1
    rows = []
    for tbl in order:
        g = groups[tbl]
        c = g["cls"]
        rules = ",".join(f"{k}:{v}" for k, v in sorted(g["rules"].items())) or "-"
        rows.append(f"{name:<28} {tbl:<6} {g['n']:5d} {c.get('ok', 0):5d} {c.get('stressed', 0):5d} "
                    f"{c.get('failing', 0):5d} {c.get('-', 0):5d} {c.get('idle', 0):5d} {g['short']:5d} "
                    f"{g['lossy']:5d}  {rules}")
    return rows


HEADER = (f"{'capture':<28} {'table':<6} {'secs':>5} {'ok':>5} {'strs':>5} {'fail':>5} {'noj':>5} {'idle':>5} "
          f"{'btsh':>5} {'lossy':>5}  rules (applied or, with *, counted only)")


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("captures", nargs="+")
    ap.add_argument("--replay")
    ap.add_argument("--emit", action="store_true")
    ap.add_argument("--no-follow", dest="follow", action="store_false")
    ap.add_argument("--chain", action="store_true")
    ap.add_argument("--dtim", type=int, default=2)
    ap.add_argument("--wnd", type=int, default=98304)
    ap.add_argument("--pus", default=DEFAULT_PUS)
    ap.add_argument("--best", type=int, default=0)
    ap.add_argument("--rec-c10", type=int, default=0)
    ap.add_argument("--nominal", type=int, default=200)
    ap.add_argument("--lines", action="store_true")
    a = ap.parse_args(argv)

    binary = None if a.emit else find_replay(a.replay)
    if binary and not os.path.exists(binary):
        print(f"coex_replay.py: host binary {binary} not found; build the host tests or pass --replay",
              file=sys.stderr)
        return 2
    rows, levels = [], []
    groups = []
    raws = []
    for path in a.captures:
        with open(path, encoding="utf-8", errors="replace") as fh:
            raws.append((os.path.basename(path), fh.readlines()))
    if a.chain:
        groups.append(("+".join(n for n, _ in raws), [r for _, r in raws]))
    else:
        groups = [(n, [r]) for n, r in raws]
    for name, rl in groups:
        if any("CXT " in ln for r in rl for ln in r):
            lines, board, notes = native_input(rl, a)
            inputs = [(lines, {}, board, notes)]
        else:
            inputs = [convert(seg, a) + ([], []) for r in rl for seg in parse_capture(r)]
        for k, (lines, tables, board, notes) in enumerate(inputs):
            label = name if len(inputs) == 1 else f"{name}#{k + 1}"
            for n in notes:
                print(f"{label}: {n}", file=sys.stderr if a.emit else sys.stdout)
            if a.emit:
                sys.stdout.write("\n".join(lines) + "\n")
                continue
            out = run_replay(binary, lines)
            if a.lines:
                print(f"== {label}")
                print("\n".join(out))
            rows += summarise(label, out, tables)
            levels += level_report(label, out, board)
    if not a.emit:
        print(HEADER)
        print("\n".join(rows))
        print("\n".join(levels))
    return 0


if __name__ == "__main__":
    sys.exit(main())
