"""Tests for tools/stats_summary.py on canned console captures in the format
of the bridge's STATS, LATE, BT and SS lines."""

import contextlib
import io
import os
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "..", "tools"))
import stats_summary  # noqa: E402


def stats_line(t, qfull=0, err=0, late=0, latemax=0, resync=0, under=(0, 0), idle0=40.0, idle1=50.0,
               heap_min=60000, blk=30000, heap_low=None):
    low = f" low={heap_low}" if heap_low is not None else ""
    return (f"I ({t * 1000}) bridge: STATS t={t} st=streaming codec=aptX-HD/auto mtu=895 pl=880 fpp=40 "
            f"pkts={t * 100} qfull={qfull} err={err} alloc=0 late={late} latemax={latemax}us@1.25 "
            f"resync={resync} work=900/2100us under={under[0]}/{under[1]} fill=12000 rssi=-3 "
            f"idle0={idle0:.1f} idle1={idle1:.1f} heap=70000 min={heap_min}{low} blk={blk} psram=3000000 "
            f"stk=1200 fmt=48000/24>24")


def late_line(t):
    return f"I ({t * 1000}) bridge: LATE hist(<=250,500,1k,2k,5k,10k,15k,>15k us)=[1,0,0,0,0,0,0,0] real=1 sil=0 starts=1 conn=1/1 disc=0 slip=0us"


def bt_line(t, txqovf=0, mdrop=0):
    return (f"I ({t * 1000}) bridge: BT cong=3/1ep maxep=2 txqovf={txqovf} mdrop={mdrop} bterr=0 role=m pkt=cc18 "
            f"txp=4..9 tlate=100 read=50 enc=300/800 alloc=5 send=40us log=async/show drop=0")


def ss_line(t):
    return (f"I ({t * 1000}) bridge: SS conn=paired sync=yes+12us stream=on/1/0 audio=speaker avail=1 in=1 rep=1 "
            f"forced=0 disc=0 flush=0 pipe_in=1 short=0 vol=50 delay=0 buf=1 starts=1 cmds=0 stk=1000 "
            f"wifi=up/-50/ch6/rc0 offer=48000/24 got=flac/48000/24")


def capture(rows, host_time=True, start=0.0):
    """rows: list of (device t, stats kwargs, bt kwargs). Every line carries
    the session's host time column when host_time is set."""
    out = []
    for i, (t, sk, bk) in enumerate(rows):
        h = start + 10.0 * i
        for line in (stats_line(t, **sk), late_line(t), bt_line(t, **bk), ss_line(t)):
            out.append((f"{h:8.2f} " if host_time else "") + line + "\n")
    return out


class StatsSummaryTest(unittest.TestCase):
    def test_counters_idle_heap(self):
        rows = []
        for i in range(31):  # 0..300 s
            t = 5 + 10 * i
            rows.append((t, dict(qfull=i // 10, err=1, late=2 * i, latemax=1000 + (5000 if i == 20 else i),
                                 resync=0, under=(10 * (i // 15), i // 15),
                                 idle0=30.0 + (i % 2), idle1=50.0 - (i % 3),
                                 heap_min=70000 - 100 * i, blk=31000 - (i % 4) * 1000),
                         dict(txqovf=i // 5, mdrop=i // 6)))
        samples, ss = stats_summary.parse(capture(rows))
        self.assertEqual(len(samples), 31)
        self.assertEqual(ss, 31)
        s = stats_summary.summarise(samples, 120.0)
        # Host times 120..300: lines i = 12..30.
        self.assertEqual(s["lines"], 19)
        self.assertEqual(s["span_s"], 180.0)
        self.assertEqual(s["qfull"], 30 // 10 - 12 // 10)
        self.assertEqual(s["err"], 0)
        self.assertEqual(s["late"], 2 * (30 - 12))
        self.assertEqual(s["txqovf"], 30 // 5 - 12 // 5)
        self.assertEqual(s["mdrop"], 30 // 6 - 12 // 6)
        self.assertEqual(s["under_n"], 2 - 0)
        self.assertEqual(s["under_frames"], 20)
        self.assertEqual(s["latemax"], 6000)
        self.assertEqual(s["min"], 70000 - 3000)
        self.assertEqual(s["blk"], 28000)
        self.assertNotIn("low", s)  # an image without the field
        self.assertEqual(s["restarts"], 0)
        idle0 = [30.0 + (i % 2) for i in range(12, 31)]
        self.assertAlmostEqual(s["idle0_mean"], sum(idle0) / len(idle0))
        self.assertEqual(s["idle0_min"], 30.0)
        self.assertEqual(s["idle1_min"], 48.0)

    def test_low_at_one_moment(self):
        # low= (lowest free heap at one moment) is read beside min= (sum of the regions' minima).
        rows = [(5 + 10 * i, dict(heap_min=60000 - 50 * i, heap_low=63000 - 40 * i), {}) for i in range(20)]
        samples, _ = stats_summary.parse(capture(rows))
        s = stats_summary.summarise(samples, 0.0)
        self.assertEqual(s["min"], 60000 - 50 * 19)
        self.assertEqual(s["low"], 63000 - 40 * 19)

    def test_device_time_without_host_column(self):
        rows = [(100 + 10 * i, dict(late=i), {}) for i in range(20)]
        samples, _ = stats_summary.parse(capture(rows, host_time=False))
        # Device time is taken relative to the first line: 0..190 s.
        self.assertEqual(samples[0]["t"], 0.0)
        self.assertEqual(samples[-1]["t"], 190.0)
        s = stats_summary.summarise(samples, 120.0)
        self.assertEqual(s["lines"], 8)
        self.assertEqual(s["late"], 7)

    def test_restart_is_counted_and_counters_continue(self):
        rows = [(10 * i, dict(late=5 * i, qfull=i), dict(txqovf=i)) for i in range(1, 21)]
        # The device restarts after the 15th line: time and counters start again.
        rows += [(10 * i, dict(late=5 * i, qfull=i), dict(txqovf=i)) for i in range(1, 6)]
        samples, _ = stats_summary.parse(capture(rows, host_time=False))
        s = stats_summary.summarise(samples, 0.0)
        self.assertEqual(s["restarts"], 1)
        self.assertEqual(s["late"], 5 * 19 + 5 * 5)
        self.assertEqual(s["qfull"], 19 + 5)
        self.assertEqual(s["txqovf"], 19 + 5)

    def test_other_lines_and_prompt_ignored(self):
        lines = ["   0.10 >>> bt stats\n", "garbage STATS without fields\n", "W (1) wifi: something t=3\n"]
        lines += capture([(130, {}, {}), (140, dict(late=3), {})], start=125.0)
        samples, _ = stats_summary.parse(lines)
        self.assertEqual(len(samples), 2)
        self.assertEqual(stats_summary.summarise(samples, 120.0)["late"], 3)

    def test_cli_side_by_side(self):
        with tempfile.TemporaryDirectory() as d:
            a = os.path.join(d, "ref.log")
            b = os.path.join(d, "size.log")
            with open(a, "w") as f:
                f.writelines(capture([(10 * i, dict(idle0=40.0), {}) for i in range(20)]))
            with open(b, "w") as f:
                f.writelines(capture([(10 * i, dict(idle0=35.0), {}) for i in range(20)]))
            out = io.StringIO()
            with contextlib.redirect_stdout(out):
                rc = stats_summary.main([a, b])
            self.assertEqual(rc, 0)
            row = [l for l in out.getvalue().splitlines() if l.startswith("idle0 mean")][0]
            self.assertEqual(row.split()[-2:], ["40.0", "35.0"])
            # A capture without statistics lines fails.
            empty = os.path.join(d, "empty.log")
            open(empty, "w").close()
            with contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(stats_summary.main([a, empty]), 1)


if __name__ == "__main__":
    unittest.main()
