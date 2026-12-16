"""Tests for tools/coex_replay.py: conversion of canned diag captures into
the replay input, and (when COEX_REPLAY names the host binary) the summary
of a converted capture run through the controller."""

import contextlib
import io
import os
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "..", "tools"))
import coex_replay  # noqa: E402


def period(t, win="off", under=0, wins=30, sat=0, oct_=2500000, retx=0):
    """One DIAG period of ten seconds ending at device time t (s), plus STATS."""
    ms = t * 1000
    return [
        f"I ({ms}) diag: DIAG wrx t={t}.000 dt=10000 rst=0/0 win={wins} sat={sat} rx=1,2",
        f"I ({ms}) diag: DIAG tcp t={t}.000 dt=10000 oct={oct_} retx={retx}/0 holes=0/0",
        f"I ({ms}) diag: DIAG lead t={t}.000 dt=10000 fill=150/190/200 n=10 under={under} rxbps=2000000",
        f"I ({ms}) diag: DIAG ctl t={t}.000 dt=10000 win={win} share=off bi=102400",
        f"I ({ms}) bridge: STATS t={t} st=streaming codec=LDAC/990 pkts={t * 187} qfull=0",
    ]


def capture(periods, extra=()):
    lines = []
    for p in periods:
        lines += p
    lines += list(extra)
    lines.sort(key=lambda s: int(s.split("(")[1].split(")")[0]))
    return [ln + "\n" for ln in lines]


def args(**kw):
    a = coex_replay.argparse.Namespace(follow=True, dtim=2, wnd=98304, pus=coex_replay.DEFAULT_PUS, best=0,
                                       rec_c10=0, nominal=200, chain=False)
    for k, v in kw.items():
        setattr(a, k, v)
    return a


class ParseTest(unittest.TestCase):
    def test_segments_and_events(self):
        cap = capture([period(10), period(20)],
                      ["W (15000) sendspin.time_burst: Time message 3/8 got no reply",
                       "W (16000) sendspin.sync_task: Lost sync", "I (17000) sendspin.sync_task: Regained sync"])
        segs = coex_replay.parse_capture(cap)
        self.assertEqual(len(segs), 1)
        kinds = [e[1] for e in segs[0]]
        self.assertEqual(kinds.count("diag"), 2)
        for k in ("unans", "lost", "regained"):
            self.assertIn(k, kinds)

    def test_restart_splits(self):
        cap = capture([period(10), period(20)]) + capture([period(10)])
        self.assertEqual(len(coex_replay.parse_capture(cap)), 2)

    def test_since_boot_dump_dropped(self):
        dump = [ln.replace("dt=10000", "dt=900000") for ln in period(5)]
        segs = coex_replay.parse_capture(capture([dump, period(15), period(25)]))
        self.assertEqual(sum(1 for e in segs[0] if e[1] == "diag"), 2)

    def test_table_of(self):
        self.assertEqual(coex_replay.table_of({"win": "3/12/0x03"}), (3, 12))
        self.assertEqual(coex_replay.table_of({"win": "off", "share": "11/89/40/2"}), (1, 11))
        self.assertIsNone(coex_replay.table_of({"win": "off", "share": "off"}))


class ConvertTest(unittest.TestCase):
    def test_spread_and_hold(self):
        segs = coex_replay.parse_capture(capture([period(10, win="3/12/0x03", under=4), period(20, win="3/12/0x03")]))
        lines, tables = coex_replay.convert(segs[0], args())
        cxt = [ln for ln in lines if ln.startswith("CXT ")]
        # From the start of the first period to the end of the last.
        self.assertEqual(len(cxt), 20)
        last = coex_replay.kv(cxt[-1][4:])
        # Counts of a period spread over its seconds: the totals survive.
        self.assertEqual(int(last["win"]), 60)
        self.assertEqual(int(last["pu"]), 4)
        self.assertEqual(int(coex_replay.kv(cxt[4][4:])["win"]), 15)
        self.assertIn("ev=start", "\n".join(lines))
        self.assertIn("ev=hold n=3 pct=12", "\n".join(lines))
        self.assertEqual(set(tables.values()), {"3/12"})

    def test_table_out_of_range_is_stock(self):
        segs = coex_replay.parse_capture(capture([period(10, win="6/10/0x03"), period(20, win="6/10/0x03")]))
        lines, _ = coex_replay.convert(segs[0], args())
        self.assertNotIn("ev=hold n=6", "\n".join(lines))
        self.assertIn("ev=stock v=on", "\n".join(lines))

    def test_bursts_from_unanswered_groups(self):
        segs = coex_replay.parse_capture(capture(
            [period(10), period(20)], ["W (13500) sendspin.time_burst: Time message 1/8 got no reply"]))
        lines, _ = coex_replay.convert(segs[0], args())
        un = [int(coex_replay.kv(ln[4:])["un"]) for ln in lines if ln.startswith("CXT ")]
        self.assertEqual(max(un), 1)


def cxt(t, pk, st="window", rule="-", oct_=0):
    """A CXT line of a build with the policy: t in s, cumulative counters."""
    return (f"I ({t * 1000 + 300}) coex: CXT t={t * 1000} pk={pk} sf=0 tq=0 md=0 pmin=150 pnom=200 pu=0 ss=1 sy=1 "
            f"bu={t // 9} un=0 ls=0 sst=1 sc=2 sb=24 sr=48000 acl=1 win={t * 3} sat=0 oct={oct_ or t * 240000} "
            f"rep=0 bn=0 bf=0 bfr=0 bus=0 rst={t * 3} lot=0 st={st} rule={rule}\n")


CX = ("I (12400) coex: CX st=window n=3 w=12/36ms fl=11 mx=12 lead=2500 sat=0/30 ts=0/1 lost=0 loss=0 "
      "cap=221~ need=84 src=1977 g=1.6 tf=3.0 bi=102400 dtim=2 lim=HQ/- chg=1 fail=0 inst=1 "
      "guard=ok rule=- tcpip=22\n")
CFG = ["I (10500) coex: CXE t=10400 ev=cfg mss=1440 wnd=98304 table=1 lead=1 stock=40/60\n",
       "I (10500) coex: CXE t=10400 ev=wifi_up bi=102400 dtim=2\n"]


class NativeTest(unittest.TestCase):
    def test_midstream_assumed_from_cx(self):
        # The trace was on before the capture began: trace lines come before
        # the repeated configuration, and no start event is in it.
        cap = [cxt(10, 1870)] + CFG + [cxt(11, 2057), cxt(12, 2245), CX, cxt(13, 2432)]
        lines, board, notes = coex_replay.native_input([cap], args())
        self.assertIn(" ev=cfg ", lines[0])
        self.assertIn(" ev=wifi_up ", lines[1])
        self.assertIn(" ev=assume st=window n=3 pct=12 fl=11 mx=12 level=0 reason=0 c10=2210 capk=0", lines[2])
        self.assertEqual(sum(1 for ln in lines if "CXT " in ln), 4)
        self.assertEqual(board, [])
        self.assertTrue(notes and "begins inside a stream" in notes[0])

    def test_midstream_without_state(self):
        cap = CFG + [cxt(11, 2057), cxt(12, 2245)]
        lines, _, notes = coex_replay.native_input([cap], args())
        self.assertFalse(any("ev=assume" in ln for ln in lines))
        self.assertIn("cannot be placed", notes[0])

    def test_status_reply_places_state(self):
        cap = CFG + ["OK coex trace: coex=stock ldac=SQ(wifi)\n", cxt(11, 1250, st="stock"), cxt(12, 1375, st="stock")]
        lines, _, _ = coex_replay.native_input([cap], args())
        self.assertIn(" ev=assume st=stock n=0 pct=0 fl=0 mx=0 level=1 reason=4", lines[2])

    def test_chain_drops_repeated_cfg_keeps_reboot(self):
        a = CFG + ["I (10600) coex: CXE t=10500 ev=start role=0 levels=1 best=0 worst=4 pus=5333,8000,10667,13333,16000 "
                   "slots=6 oct=677 rate=48000 src=1977984\n", cxt(11, 0), cxt(12, 187)]
        b = [ln.replace("t=10400", "t=20400") for ln in CFG] + [cxt(21, 1870), cxt(22, 2057)]
        c = [ln.replace("t=10400", "t=2000") for ln in CFG] + [cxt(3, 0, st="idle")]
        lines, board, _ = coex_replay.native_input([a, b, c], args())
        cfgs = [ln for ln in lines if " ev=cfg " in ln]
        self.assertEqual(len(cfgs), 2)          # the first boot's, and the one after the restart
        self.assertIn("t=2000", cfgs[1])
        self.assertFalse(any("ev=assume" in ln for ln in lines))  # the start event placed the stream
        self.assertEqual(board, [])

    def test_board_rules(self):
        cap = CFG + [CX, cxt(11, 2057), cxt(12, 2245, rule="next-period"), cxt(13, 2432, rule="fail*")]
        _, board, _ = coex_replay.native_input([cap], args())
        self.assertEqual(board, [(12000, "next-period")])


@unittest.skipUnless(os.environ.get("COEX_REPLAY"), "COEX_REPLAY not set")
class MidstreamTest(unittest.TestCase):
    def test_midstream_and_gap(self):
        # A stream already at the top level on period 3: the replay holds it
        # there from the first sample, and a gap of ten seconds between two
        # captures is a new base, not ten seconds of counters in one.
        with tempfile.TemporaryDirectory() as d:
            p1, p2 = os.path.join(d, "a.log"), os.path.join(d, "b.log")
            with open(p1, "w") as fh:
                fh.writelines([cxt(10, 1870)] + CFG + [CX] + [cxt(t, t * 187) for t in range(11, 30)])
            with open(p2, "w") as fh:
                fh.writelines([cxt(t, t * 187) for t in range(40, 60)])
            buf = io.StringIO()
            with contextlib.redirect_stdout(buf):
                rc = coex_replay.main(["--no-follow", "--chain", "--lines", p1, p2])
            self.assertEqual(rc, 0)
            out = buf.getvalue()
            self.assertIn("ev=assume st=window", out)
            self.assertIn("t=40000 gap=", out)
            self.assertIn("replay level changes: none", out)
            self.assertNotIn("lvl=1", out)

@unittest.skipUnless(os.environ.get("COEX_REPLAY"), "COEX_REPLAY not set")
class RunTest(unittest.TestCase):
    def test_summary(self):
        with tempfile.TemporaryDirectory() as d:
            p = os.path.join(d, "cap.log")
            with open(p, "w") as fh:
                fh.writelines(capture([period(t, win="3/12/0x03") for t in (10, 20, 30, 40)]))
            buf = io.StringIO()
            with contextlib.redirect_stdout(buf):
                rc = coex_replay.main([p])
            self.assertEqual(rc, 0)
            out = buf.getvalue().splitlines()
            self.assertTrue(out[0].startswith("capture"))
            self.assertTrue(any(ln.startswith("cap.log") and " 3/12 " in ln for ln in out[1:]))


REPLAY_DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "coex_policy", "replay")


@unittest.skipUnless(os.environ.get("COEX_REPLAY"), "COEX_REPLAY not set")
class RegressionTest(unittest.TestCase):
    """Trace excerpts of streams at the top level in which an earlier
    controller lowered the level on its own (the board's rules in each
    file): seconds of refused packets the queue absorbed, a track change,
    stress at the window's limit without harm to the audio. Replayed
    through the controller of this build, the stream keeps the top level;
    a change up to it is the end of settle."""

    def replay(self, name):
        buf = io.StringIO()
        with contextlib.redirect_stdout(buf):
            rc = coex_replay.main(["--no-follow", os.path.join(REPLAY_DIR, name)])
        self.assertEqual(rc, 0)
        out = buf.getvalue().splitlines()
        changes = [ln.split(": replay level changes: ", 1)[1] for ln in out if ": replay level changes: " in ln]
        board = [ln.split(": board rules applied: ", 1)[1] for ln in out if ": board rules applied: " in ln]
        self.assertEqual(len(changes), 1)
        self.assertEqual(len(board), 1)
        return changes[0], board[0]

    def check_holds(self, name, board_rule):
        changes, board = self.replay(name)
        self.assertIn(board_rule, board)
        if changes != "none":
            for c in changes.split():
                self.assertRegex(c, r"^\d+:\w+->HQ\(", f"{name}: {changes}")

    def test_bt_blip(self):
        self.check_holds("top_bt_blip.log", "bt-short")

    def test_track_change(self):
        self.check_holds("track_change.log", "next-period")

    def test_stress_at_limit(self):
        self.check_holds("stress_at_limit.log", "level-down")

    def test_after_climb(self):
        self.check_holds("after_climb.log", "level-down")

    def test_stress_hold(self):
        self.check_holds("stress_hold.log", "level-down")


if __name__ == "__main__":
    unittest.main()
