#!/usr/bin/env python3
"""Generated input of coex_replay for the decision reference
(test coex_policy.reference.*).

    gen_input.py SEED [SECONDS]

Writes to stdout a deterministic sequence of CXE events and CXT samples:
streams that start and stop, plan changes, held tables, the setting, Wi-Fi
lost and back, and per second a sample whose counters follow a regime that
changes every few seconds (healthy, Wi-Fi saturated, unanswered time-sync
messages, underruns, lost sync, TCP repairs, refused and dropped Bluetooth
packets, a second ACL link, another library table, track changes, an idle
stream, a format change, gaps between captures). It is open loop: the
samples do not follow the replay's decisions. Its purpose is to drive the
policy through many of its paths so that a change of the code that
should not change a decision can be checked against the stored output.

Only random.random() of a seeded generator is used: Python keeps its
sequence for a given seed across versions.
"""

import random
import sys

PUS = (5333, 8000, 10667, 13333, 16000)
KEYS = ("pk", "sf", "tq", "md", "pmin", "pnom", "pu", "ss", "sy", "bu", "un", "ls", "sst", "sc", "sb", "sr",
        "acl", "win", "sat", "oct", "rep", "bn", "bf", "bfr", "bus", "rst", "lot")
REGIMES = ("healthy", "healthy", "healthy", "sat", "unans", "under", "lost", "repairs", "refused", "heavy",
           "drops", "acl", "other", "idle", "desync", "harm")


class Gen:
    def __init__(self, seed):
        self.r = random.Random(seed)
        self.t = 1000
        self.c = {k: 0 for k in KEYS}
        self.c.update(pmin=180, pnom=200, ss=0, sy=1, sc=2, sb=24, sr=48000, acl=1)
        self.out = []
        self.stream = False
        self.level_pps = 187
        self.n = 3
        self.regime = "healthy"
        self.regime_left = 0
        self.burst_in = 9

    def u(self):
        return self.r.random()

    def i(self, lo, hi):
        """An integer in [lo, hi]."""
        return lo + int(self.u() * (hi - lo + 1))

    def pick(self, seq):
        return seq[int(self.u() * len(seq))]

    def ev(self, text):
        self.out.append(f"CXE t={self.t} {text}")

    def link(self):
        best = self.pick((0, 0, 0, 1))
        rate = self.pick((48000, 48000, 48000, 96000))
        role = 0 if self.u() < 0.9 else 1
        slots = self.pick((6, 6, 4))
        src = self.pick((1977984, 1765000, 1543500, 3955968 if rate == 96000 else 2304000))
        pus = list(PUS)
        if self.u() < 0.15:
            pus[0] = 4000  # a top level the link cannot carry
        text = (f"role={role} levels=1 best={best} worst=4 pus={','.join(map(str, pus))} slots={slots} oct=671 "
                f"rate={rate} src={src}")
        if self.u() < 0.4:
            text += (f" rec_c10={self.pick((1800, 2210, 2400, 2600))} rec_exact={self.i(0, 1)} "
                     f"rec_level={self.pick((0, 0, 1, 255))} rec_mode={self.i(0, 1)} rec_n={self.i(1, 4)} "
                     f"rec_rate={rate} rec_tf={self.i(0, 3)}")
        self.level_pps = 1000000 // pus[best]
        return text

    def sample(self):
        c = self.c
        rg = self.regime
        if self.stream:
            c["ss"] = 1
            pps = self.level_pps + self.i(-3, 3)
            ref = 0
            if rg == "refused":
                ref = self.i(0, 6) if self.u() < 0.7 else 0
            elif rg == "heavy":
                ref = self.i(5, 30) if self.u() < 0.5 else 0
            pk = max(0, pps - ref)
            c["pk"] += pk
            if self.u() < 0.8:
                c["sf"] += ref
            else:
                c["tq"] += ref
            if rg == "drops" and self.u() < 0.3:
                c["md"] += self.i(1, 4)
            win = 10 // self.n + self.i(0, 1)
            c["win"] += win
            sat_frac = {"sat": 0.7, "unans": 0.3}.get(rg, 0.1)
            c["sat"] += int(win * sat_frac * (0.5 + self.u()))
            oct = 240000 + self.i(-20000, 20000)
            if rg == "idle":
                oct = self.i(0, 2000)
            c["oct"] += oct
            if rg == "repairs":
                c["rep"] += self.i(2, 8)
            elif self.u() < 0.05:
                c["rep"] += 1
            if rg == "under" and self.u() < 0.5:
                c["pu"] += self.i(1, 3)
            if rg == "harm" and self.u() < 0.3:
                c["pu"] += 1
            c["pmin"] = 180 - self.i(0, 40)
            if rg in ("sat", "harm") and self.u() < 0.3:
                c["pmin"] = self.i(40, 95)
            c["sy"] = 0 if rg == "desync" and self.u() < 0.7 else 1
            if rg == "lost" and self.u() < 0.2:
                c["ls"] += 1
            self.burst_in -= 1
            if self.burst_in <= 0:
                c["bu"] += 1
                self.burst_in = 9
            if rg in ("unans", "sat") and self.u() < 0.5:
                c["un"] += self.i(1, 3)
            if self.u() < 0.01:
                c["sst"] += 1  # a track change
            bn = win if self.u() < 0.9 else 0
            c["bn"] += bn
            c["bf"] += bn * self.i(2500, 6000)
            c["bfr"] += bn * self.i(15, 25)
            c["bus"] += bn * self.i(8000, 14000)
        else:
            c["ss"] = 0
            c["win"] += 10
            c["oct"] += self.i(0, 500)
        c["rst"] += 10 // self.n
        c["acl"] = 2 if rg == "acl" else 1
        c["lot"] = 1 if rg == "other" and self.u() < 0.8 else 0
        fields = " ".join(f"{k}={c[k]}" for k in KEYS)
        self.out.append(f"CXT t={self.t} {fields}")

    def step_time(self):
        if self.u() < 0.004:
            self.t += self.i(3000, 20000)  # a gap between two captures
        else:
            self.t += 1000 + self.i(-15, 15)

    def run(self, seconds):
        self.u()  # drawn and unused, so that a seed keeps its sequence
        cfg_table = 1 if self.u() < 0.9 else 0
        cfg_lead = 1 if self.u() < 0.8 else 0
        self.ev(f"ev=cfg mss=1440 wnd=98304 table={cfg_table} lead={cfg_lead} stock=40/60")
        self.ev(f"ev=wifi_up bi=102400 dtim={self.pick((1, 2, 2, 3))}")
        wifi_down = 0
        for _ in range(seconds):
            self.step_time()
            if self.regime_left <= 0:
                self.regime = self.pick(REGIMES)
                self.regime_left = self.i(5, 60)
                if self.stream and self.u() < 0.05:
                    self.c["sr"] = 44100 if self.c["sr"] == 48000 else 48000  # a format change
            self.regime_left -= 1
            if wifi_down > 0:
                wifi_down -= 1
                if wifi_down == 0:
                    self.ev(f"ev=wifi_up bi={self.pick((102400, 102400, 204800))} dtim={self.pick((1, 2, 3))}")
            x = self.u()
            if not self.stream and x < 0.08:
                self.ev("ev=start " + self.link())
                self.stream = True
            elif self.stream and x < 0.002:
                self.ev("ev=stop")
                self.stream = False
            elif self.stream and x < 0.004:
                self.ev("ev=plan " + self.link())
            elif self.stream and x < 0.0048:
                lv = f" level={self.i(0, 4)}" if self.u() < 0.3 else ""
                self.ev(f"ev=hold n={self.i(1, 4)} pct={self.i(5, 30)} s={self.i(10, 120)}{lv}")
            elif x < 0.0075:
                self.ev("ev=hold n=0")
            elif x < 0.0085:
                self.ev(f"ev=stock v={'on' if self.u() < 0.5 else 'off'}")
            elif x < 0.0105 and wifi_down == 0:
                self.ev("ev=wifi_lost")
                wifi_down = self.i(1, 8)
            if self.stream and self.u() < 0.02:
                self.n = self.i(1, 4)
            self.sample()
        return self.out


def main(argv):
    seed = int(argv[1])
    seconds = int(argv[2]) if len(argv) > 2 else 2000
    sys.stdout.write("\n".join(Gen(seed).run(seconds)) + "\n")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
