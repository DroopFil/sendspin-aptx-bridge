#!/usr/bin/env python3
"""Relative quality check of the AAC encoder.

Encodes generated items with the project's AAC wrapper (faac_enc_wrap),
decodes them with FAAD (faad_dec), and measures against the input:

  NMR    noise-to-mask ratio: the coding error's energy per critical band
         against a masking threshold made from the input (band energies
         spread across bands with fixed slopes, lowered by a fixed offset,
         never below the threshold in quiet with full scale taken as
         96 dB SPL); averaged over bands in the linear domain per frame of
         2048 samples, then per second and per item. Lower is better;
         below 0 dB the error lies under the threshold of this model.
  BW     coded bandwidth: the highest frequency at which the decoded noise
         item keeps at least a tenth of the input's power.
  PRE    pre-echo: error energy in the 20 ms before each attack of the
         attack item, against the attack's own energy in the 20 ms after.

The same items go through ffmpeg's AAC encoder at the same rates (a known
encoder as the reference point), and through ffmpeg's SBC (bit pool 53,
the usual high-quality setting) and classic aptX, the codecs AAC would
replace (SBC at 328 kbit/s, near the bit pool 53 sinks commonly accept);
those columns are left out when ffmpeg is not on the path. Corpus figures
are the mean over the items of CORPUS of each item's mean NMR in dB, and
the worst second over those items. The
model is simple and relative: it ranks encoders on the same items, it
says nothing about audibility.

Pass: no decode error; BW at least 17 kHz at 320 kbit/s; mean and
worst-second NMR at 320 kbit/s not worse than ffmpeg's AAC encoder at the
same rate by more than 3 dB; mean NMR better than SBC's. A failed check
prints its figures. The thresholds are a deliberate quality floor:
change them as a decision about the encoder, never to make a run pass.

    aac_quality.py --enc <faac_enc_wrap> --dec <faad_dec> --gen <faac_gen> --work <dir> [--seconds N]
"""

import argparse
import os
import shutil
import subprocess
import sys

try:
    import numpy as np
except ImportError:
    print("numpy not found: skipped")
    sys.exit(0)

FS_BLOCK = 2048
HOP = 1024
OFFSET_DB = 10.0       # mask below the spread band energy
SLOPE_LO_DB = 27.0     # dB per bark towards lower bands
SLOPE_HI_DB = 12.0     # dB per bark towards higher bands
ITEMS = ("music", "attack", "noise", "sweep", "edge")
# Items of the corpus figures. "edge" (full-scale squares and alternation)
# is reported but left out: its decoded overshoot is clipped by ffmpeg's
# 32-bit output and not by FAAD's 24-in-32 output, so the comparison would
# measure the decoders' clipping rather than the encoders.
CORPUS = ("music", "attack", "noise", "sweep")


def run(cmd):
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    if r.returncode != 0:
        raise RuntimeError(f"{' '.join(cmd)}: {r.stdout}{r.stderr}")
    return r.stdout


def load(path, scale=1.0):
    x = np.fromfile(path, dtype="<i4").astype(np.float64) * scale / 8388608.0
    return x.reshape(-1, 2)


def align(ref, dec):
    """dec shifted so that it lines up with ref (lag 0..8192)."""
    n = min(len(ref), len(dec), 5 * 48000)
    a = ref[:n, 0] + ref[:n, 1]
    b = dec[:n + 8192, 0] + dec[:n + 8192, 1]
    m = 1 << int(np.ceil(np.log2(len(a) + len(b))))
    c = np.fft.irfft(np.fft.rfft(b, m) * np.conj(np.fft.rfft(a, m)), m)
    lag = int(np.argmax(c[:8193]))
    d = dec[lag:]
    k = min(len(ref), len(d))
    return ref[:k], d[:k], lag


def bark(f):
    return 13.0 * np.arctan(0.00076 * f) + 3.5 * np.arctan((f / 7500.0) ** 2)


class Model:
    def __init__(self, rate):
        f = np.fft.rfftfreq(FS_BLOCK, 1.0 / rate)
        z = bark(f)
        self.band = np.minimum(z.astype(int), 24)
        self.nb = self.band.max() + 1
        zc = np.arange(self.nb) + 0.5
        d = zc[None, :] - zc[:, None]  # masker row, maskee column
        s_db = np.where(d >= 0, -SLOPE_HI_DB * d, SLOPE_LO_DB * d)
        self.spread = 10.0 ** (s_db / 10.0)
        fk = np.maximum(f, 20.0) / 1000.0
        ath_db = 3.64 * fk ** -0.8 - 6.5 * np.exp(-0.6 * (fk - 3.3) ** 2) + 1e-3 * fk ** 4
        ath = 10.0 ** ((np.minimum(ath_db, 120.0) - 96.0) / 10.0) * (FS_BLOCK / 4.0)
        self.ath_band = np.array([ath[self.band == b].min() * (self.band == b).sum() for b in range(self.nb)])
        self.win = np.hanning(FS_BLOCK)

    def band_energy(self, x):
        n = (len(x) - FS_BLOCK) // HOP + 1
        idx = np.arange(FS_BLOCK)[None, :] + HOP * np.arange(n)[:, None]
        spec = np.abs(np.fft.rfft(x[idx] * self.win, axis=1)) ** 2
        e = np.zeros((n, self.nb))
        for b in range(self.nb):
            e[:, b] = spec[:, self.band == b].sum(axis=1)
        return e

    def nmr(self, ref, dec):
        """NMR per frame in dB, both channels."""
        out = []
        for ch in range(2):
            er = self.band_energy(ref[:, ch])
            en = self.band_energy(dec[:, ch] - ref[:, ch])
            mask = np.maximum(er @ self.spread * 10.0 ** (-OFFSET_DB / 10.0), self.ath_band[None, :])
            out.append(np.mean(en / mask, axis=1))
        return 10.0 * np.log10(np.maximum((out[0] + out[1]) / 2.0, 1e-12))


def bandwidth(ref, dec, rate):
    f = np.fft.rfftfreq(FS_BLOCK, 1.0 / rate)
    win = np.hanning(FS_BLOCK)
    n = (len(ref) - FS_BLOCK) // HOP
    pr = np.zeros(len(f))
    pd = np.zeros(len(f))
    for i in range(0, n, 4):
        s = slice(i * HOP, i * HOP + FS_BLOCK)
        pr += np.abs(np.fft.rfft(ref[s, 0] * win)) ** 2
        pd += np.abs(np.fft.rfft(dec[s, 0] * win)) ** 2
    ok = np.nonzero((pd > 0.1 * pr) & (pr > 0))[0]
    return float(f[ok.max()]) if len(ok) else 0.0


def pre_echo(ref, dec, rate):
    m = (ref[:, 0] + ref[:, 1]) / 2.0
    e = (dec[:, 0] + dec[:, 1]) / 2.0 - m
    w = int(rate * 0.001)
    env = np.convolve(m * m, np.ones(w) / w, mode="same")
    span = int(rate * 0.02)
    vals = []
    i = span
    while i < len(m) - span:
        before = env[i - 10 * w:i - w].mean() if i > 10 * w else 0.0
        if env[i] > 100.0 * (before + 1e-12) and env[i] > 1e-4:
            pe = np.sum(e[i - span:i - w] ** 2)
            at = np.sum(m[i:i + span] ** 2)
            vals.append(10.0 * np.log10(max(pe, 1e-15) / at))
            i += span * 5
        else:
            i += w
    return float(np.mean(vals)) if vals else float("nan"), len(vals)


def per_second(nmr_frames, rate):
    """NMR per second from the second second on: every item starts at full
    level at its first sample, and both encoders' first frames code that
    onset from nothing, which a stream does once and not per second."""
    fps = max(1, int(round(rate / HOP)))
    nmr_frames = nmr_frames[fps:]
    k = len(nmr_frames) // fps
    if k == 0:
        return np.array([np.mean(nmr_frames)])
    lin = 10.0 ** (nmr_frames[:k * fps].reshape(k, fps) / 10.0)
    return 10.0 * np.log10(lin.mean(axis=1))


def ffmpeg_codec(ffmpeg, src, rate, codec, args, fmt, work, tag):
    """src32: the item at full 32-bit scale, as ffmpeg reads s32le."""
    enc = os.path.join(work, f"{tag}.{fmt}")
    out = os.path.join(work, f"{tag}.s32le")
    src_fmt = ["-f", "s32le", "-ar", str(rate), "-ac", "2", "-i", src]
    demux = {"adts": "aac"}.get(fmt, fmt)
    run([ffmpeg, "-nostdin", "-v", "error", "-y"] + src_fmt + ["-c:a", codec] + args + ["-f", fmt, enc])
    run([ffmpeg, "-nostdin", "-v", "error", "-y", "-f", demux] + (["-ar", str(rate)] if fmt in ("aptx",) else [])
        + ["-i", enc, "-f", "s32le", "-acodec", "pcm_s32le", "-ar", str(rate), "-ac", "2", out])
    return out, 1.0 / 256.0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--enc", required=True)
    ap.add_argument("--dec", required=True)
    ap.add_argument("--gen", required=True)
    ap.add_argument("--work", required=True)
    ap.add_argument("--seconds", type=int, default=10)
    o = ap.parse_args()
    os.makedirs(o.work, exist_ok=True)
    ffmpeg = shutil.which("ffmpeg")
    report = []
    fail = []

    def say(line):
        print(line)
        report.append(line)

    if not ffmpeg:
        say("ffmpeg not found: the reference columns (ffmpeg AAC, SBC, aptX) are left out")

    for rate in (48000, 44100):
        model = Model(rate)
        p3 = 992 * 8 * rate // 1024
        p2 = 651 * 8 * rate // 1024
        a2 = 232000 if rate == 48000 else 213000
        cases = [("faac 320 3dh5", ["--br", "320000", "--peak", str(p3)], 320000),
                 ("faac 320 3dh5 cbr", ["--br", "320000", "--peak", str(p3), "--rc", "cbr"], 320000),
                 (f"faac {a2 // 1000} 2dh5", ["--br", str(a2), "--peak", str(p2)], a2),
                 ("faac 256", ["--br", "256000", "--peak", str(p3)], 256000)]
        refs = [(f"ffmpeg-aac {r // 1000}", "aac", ["-b:a", str(r)], "adts", r) for r in (320000, a2, 256000)]
        refs += [("sbc 328k", "sbc", ["-b:a", "328k"], "sbc", 0),
                 ("aptx", "aptx", [], "aptx", 0)]
        say(f"\n== {rate} Hz: NMR mean / worst second (dB), bandwidth on noise (Hz), pre-echo on attack (dB)")
        res = {}
        for item in ITEMS:
            src = os.path.join(o.work, f"{item}_{rate}.s32le")
            if not os.path.exists(src):
                run([o.gen, item, str(rate), str(o.seconds), src])
            ref = load(src)
            rows = []
            for name, args, _ in cases:
                tag = f"{item}_{rate}_{name.replace(' ', '_')}"
                au = os.path.join(o.work, tag + ".au")
                pcm = os.path.join(o.work, tag + ".s32le")
                try:
                    run([o.enc, src, au, "--rate", str(rate)] + args)
                    run([o.dec, au, pcm, "--rate", str(rate)])
                except RuntimeError as e:
                    fail.append(f"{name} {item} {rate}: {e}")
                    continue
                rows.append((name, pcm, 1.0))
            if ffmpeg:
                src32 = os.path.join(o.work, f"{item}_{rate}.full.s32le")
                (np.fromfile(src, dtype="<i4").astype(np.int64) * 256).astype("<i4").tofile(src32)
                for name, codec, args, fmt, _ in refs:
                    tag = f"{item}_{rate}_{name.replace(' ', '_')}"
                    try:
                        pcm, sc = ffmpeg_codec(ffmpeg, src32, rate, codec, args, fmt, o.work, tag)
                        rows.append((name, pcm, sc))
                    except RuntimeError as e:
                        say(f"  {name}: not available ({str(e).splitlines()[-1][:80]})")
            for name, pcm, sc in rows:
                r, d, lag = align(ref, load(pcm, sc))
                nf = model.nmr(r, d)
                ps = per_second(nf, rate)
                mean = 10.0 * np.log10(np.mean(10.0 ** (nf / 10.0)))
                entry = res.setdefault(name, {})
                entry[item] = (mean, float(ps.max()))
                if item == "noise":
                    entry["bw"] = bandwidth(r, d, rate)
                if item == "attack":
                    entry["pre"] = pre_echo(r, d, rate)
        for name, entry in res.items():
            items = " ".join(f"{i}={entry[i][0]:6.1f}/{entry[i][1]:6.1f}" for i in ITEMS if i in entry)
            corpus = float(np.mean([entry[i][0] for i in CORPUS if i in entry]))
            worst = max(entry[i][1] for i in CORPUS if i in entry)
            entry["corpus"] = (corpus, worst)
            pre = entry.get("pre", (float("nan"), 0))
            say(f"  {name:20s} mean {corpus:6.1f} worst {worst:6.1f}  bw {entry.get('bw', 0):7.0f}  "
                f"pre {pre[0]:6.1f} ({pre[1]} attacks)  [{items}]")
        main_case = res.get("faac 320 3dh5")
        if main_case is None:
            fail.append(f"{rate}: no result at 320 kbit/s")
            continue
        if main_case.get("bw", 0) < 17000:
            fail.append(f"{rate}: bandwidth {main_case.get('bw', 0):.0f} Hz below 17 kHz at 320 kbit/s")
        ref_aac = res.get("ffmpeg-aac 320")
        if ref_aac:
            if main_case["corpus"][0] > ref_aac["corpus"][0] + 3.0:
                fail.append(f"{rate}: mean NMR {main_case['corpus'][0]:.1f} dB more than 3 dB above "
                            f"ffmpeg's AAC ({ref_aac['corpus'][0]:.1f} dB)")
            if main_case["corpus"][1] > ref_aac["corpus"][1] + 3.0:
                fail.append(f"{rate}: worst-second NMR {main_case['corpus'][1]:.1f} dB more than 3 dB above "
                            f"ffmpeg's AAC ({ref_aac['corpus'][1]:.1f} dB)")
        sbc = res.get("sbc 328k")
        if sbc and main_case["corpus"][0] >= sbc["corpus"][0]:
            fail.append(f"{rate}: mean NMR {main_case['corpus'][0]:.1f} dB not better than SBC's "
                        f"({sbc['corpus'][0]:.1f} dB)")

    with open(os.path.join(o.work, "report.txt"), "w", encoding="utf-8") as f:
        f.write("\n".join(report + [""] + [f"FAIL {x}" for x in fail]) + "\n")
    for x in fail:
        print(f"FAIL {x}")
    print("quality check:", "failed" if fail else "within the start values")
    return 1 if fail else 0


if __name__ == "__main__":
    sys.exit(main())
