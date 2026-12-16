#!/usr/bin/env python3
"""Summary of the bridge's statistics lines in one or more console captures.

    tools/stats_summary.py [--skip SECONDS] CAPTURE...

Reads the STATS, BT and SS lines the bridge prints every 10 s (captures of
tools/session.sh or tools/monitor.sh, or a plain log), drops the warm-up
(the first 120 s by default) and prints, one column per capture:

  - mean and minimum CPU idle per core (idle0, idle1), in percent;
  - the increase over the run of the cumulative error counters: send queue
    full (qfull), other send errors (err), late packets (late), resyncs,
    underruns (count and frames), Bluetooth transmit queue overflows
    (txqovf) and dropped media packets (mdrop);
  - the largest late-packet delay (latemax) of any statistics window;
  - the lowest internal heap since boot, as the sum of the heap regions'
    minima (min=) and as the lowest free heap at one moment (low=; images
    without it show "-"), and the smallest largest free internal block
    (blk=).

A counter that goes down between two lines means the device restarted
(the counters start again at zero); such restarts are counted and shown,
and the increase is summed over the pieces. Times come from the capture's
own time column when the lines carry one (tools/session.sh writes the
seconds since the start of the capture in front of every line), otherwise
from the STATS line's t= field.
"""

import argparse
import re
import sys

COUNTERS = ("qfull", "err", "late", "resync", "under_n", "under_frames", "txqovf", "mdrop")

_TIME = re.compile(r"^\s*(\d+\.\d+)\s")
_STATS = re.compile(r"\bSTATS t=(\d+)\b(.*)")
_BT = re.compile(r"\bBT cong=\S+(.*)")
_SS = re.compile(r"\bSS conn=\S+")
_FIELD = re.compile(r"\b([a-z0-9]+)=([^\s]+)")


def _fields(text):
    return {k: v for k, v in _FIELD.findall(text)}


def _num(text):
    m = re.match(r"[-+]?\d+(?:\.\d+)?", text)
    return float(m.group(0)) if m else None


def parse(lines):
    """Return a list of samples, one per STATS line, with the BT counters of
    the BT line that follows it. Each sample: {'t': seconds, field: value}."""
    samples = []
    t0_dev = None
    last_dev = None
    offset = 0
    ss_lines = 0
    for raw in lines:
        line = raw.rstrip("\n")
        m = _STATS.search(line)
        if m:
            dev_t = int(m.group(1))
            restarted = last_dev is not None and dev_t < last_dev
            if restarted:
                # Device time starts again at zero; keep the run's time going.
                offset += last_dev - dev_t
            last_dev = dev_t
            if t0_dev is None:
                t0_dev = dev_t
            host = _TIME.match(line)
            f = _fields(m.group(2))
            s = {"restart": restarted,
                 "t": float(host.group(1)) if host else float(dev_t + offset - t0_dev)}
            for key in ("qfull", "err", "late", "resync", "min", "low", "blk"):
                if key in f:
                    s[key] = _num(f[key])
            if "latemax" in f:
                s["latemax"] = _num(f["latemax"])
            for key in ("idle0", "idle1"):
                if key in f:
                    s[key] = _num(f[key])
            if "under" in f and "/" in f["under"]:
                frames, count = f["under"].split("/", 1)
                s["under_frames"] = _num(frames)
                s["under_n"] = _num(count)
            samples.append(s)
            continue
        m = _BT.search(line)
        if m and samples:
            f = _fields(m.group(1))
            for key in ("txqovf", "mdrop"):
                if key in f:
                    samples[-1][key] = _num(f[key])
            continue
        if _SS.search(line):
            ss_lines += 1
    return samples, ss_lines


def summarise(samples, skip_s):
    kept = [s for s in samples if s["t"] >= skip_s]
    out = {"lines": len(kept)}
    if not kept:
        return out
    out["span_s"] = kept[-1]["t"] - kept[0]["t"]
    for key in ("idle0", "idle1"):
        vals = [s[key] for s in kept if key in s]
        if vals:
            out[key + "_mean"] = sum(vals) / len(vals)
            out[key + "_min"] = min(vals)
    for key in COUNTERS:
        inc, prev = 0.0, None
        for s in kept:
            if key not in s:
                continue
            v = s[key]
            if prev is not None:
                # After a restart the counter starts from zero again.
                inc += v if (s["restart"] or v < prev) else v - prev
            prev = v
        if prev is not None:
            out[key] = inc
    out["restarts"] = sum(1 for s in kept[1:] if s["restart"])
    for key, fn in (("latemax", max), ("min", min), ("low", min), ("blk", min)):
        vals = [s[key] for s in kept if key in s]
        if vals:
            out[key] = fn(vals)
    return out


ROWS = (
    ("statistics lines used", "lines", "{:.0f}"),
    ("time covered (s)", "span_s", "{:.0f}"),
    ("idle0 mean (%)", "idle0_mean", "{:.1f}"),
    ("idle0 min (%)", "idle0_min", "{:.1f}"),
    ("idle1 mean (%)", "idle1_mean", "{:.1f}"),
    ("idle1 min (%)", "idle1_min", "{:.1f}"),
    ("qfull increase", "qfull", "{:.0f}"),
    ("err increase", "err", "{:.0f}"),
    ("late increase", "late", "{:.0f}"),
    ("resync increase", "resync", "{:.0f}"),
    ("underruns increase", "under_n", "{:.0f}"),
    ("underrun frames increase", "under_frames", "{:.0f}"),
    ("txqovf increase", "txqovf", "{:.0f}"),
    ("mdrop increase", "mdrop", "{:.0f}"),
    ("largest latemax (us)", "latemax", "{:.0f}"),
    ("lowest internal heap min= (bytes)", "min", "{:.0f}"),
    ("lowest at one moment low= (bytes)", "low", "{:.0f}"),
    ("smallest largest block blk= (bytes)", "blk", "{:.0f}"),
    ("restarts seen", "restarts", "{:.0f}"),
)


def format_table(names, summaries):
    rows = [["", *names]]
    for label, key, fmt in ROWS:
        rows.append([label, *((fmt.format(s[key]) if key in s else "-") for s in summaries)])
    widths = [max(len(r[i]) for r in rows) for i in range(len(rows[0]))]
    lines = []
    for n, r in enumerate(rows):
        lines.append("  ".join(c.ljust(widths[i]) if i == 0 else c.rjust(widths[i]) for i, c in enumerate(r)).rstrip())
        if n == 0:
            lines.append("  ".join("-" * w for w in widths))
    return "\n".join(lines)


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    p.add_argument("captures", nargs="+", metavar="CAPTURE")
    p.add_argument("--skip", type=float, default=120.0, metavar="SECONDS",
                   help="warm-up dropped at the start of each capture (default 120)")
    args = p.parse_args(argv)
    summaries = []
    for path in args.captures:
        with open(path, encoding="utf-8", errors="replace") as f:
            samples, _ = parse(f)
        summaries.append(summarise(samples, args.skip))
    print(format_table(args.captures, summaries))
    return 0 if all(s.get("lines") for s in summaries) else 1


if __name__ == "__main__":
    sys.exit(main())
