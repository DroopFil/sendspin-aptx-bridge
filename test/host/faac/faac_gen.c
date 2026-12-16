/*
 * Test signals for the AAC encoder tests: interleaved stereo, 24-bit values
 * in little-endian int32 ("s32le"), deterministic (integer PRNG, fixed
 * formulas), always a whole number of 1024-frame blocks.
 *
 *   faac_gen <signal> <rate> <seconds> <out.s32le>
 *
 * Signals:
 *   music    chords with note envelopes, panned voices and a little noise;
 *            uses the low eight bits
 *   music16  the same, rounded to 16 bits (low eight bits zero)
 *   attack   a quiet tone with sharp noise bursts and clicks at irregular
 *            intervals: forces short windows, the case for pre-echo
 *   noise    white noise, uncorrelated, then identical, then opposite in
 *            the two channels
 *   sweep    logarithmic sine sweep 20 Hz to the Nyquist rate, the right
 *            channel delayed
 *   edge     full-scale squares, +max/-max alternation, silence then an
 *            impulse, DC offsets, full-scale noise
 *   impulse  silence with single-sample impulses every 0.5 s (delay test)
 */

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FULL 8388607.0

static uint32_t s_rng = 0x12345678u;

static uint32_t rng(void)
{
    s_rng ^= s_rng << 13;
    s_rng ^= s_rng >> 17;
    s_rng ^= s_rng << 5;
    return s_rng;
}

/* uniform in [-1, 1) */
static double urand(void)
{
    return (double)(int32_t)rng() / 2147483648.0;
}

static int32_t clip24(double v)
{
    if (v > FULL) {
        return (int32_t)FULL;
    }
    if (v < -FULL - 1.0) {
        return (int32_t)(-FULL - 1.0);
    }
    return (int32_t)lrint(v);
}

static int32_t round16(int32_t v)
{
    int32_t r = (v + 128) >> 8;
    if (r > 32767) {
        r = 32767;
    }
    return r * 256;
}

static void gen_music(int32_t *pcm, size_t frames, double rate, int to16)
{
    static const double chords[4][3] = {
        { 220.0, 277.18, 329.63 }, { 196.0, 246.94, 293.66 },
        { 174.61, 220.0, 261.63 }, { 164.81, 207.65, 246.94 },
    };
    const size_t note = (size_t)(rate * 0.5);
    for (size_t i = 0; i < frames; i++) {
        size_t n = i / note;
        double t_in = (double)(i % note) / rate;
        double env = (1.0 - exp(-t_in / 0.004)) * exp(-t_in / 0.35);
        const double *c = chords[n % 4];
        double l = 0.0, r = 0.0;
        for (int v = 0; v < 3; v++) {
            double f = c[v] * (1 << (n % 3));
            double ph = 2.0 * M_PI * f * (double)i / rate;
            /* a few harmonics per voice, decaying with order */
            double s = sin(ph) + 0.5 * sin(2 * ph + 0.3) + 0.25 * sin(3 * ph + 0.7) + 0.12 * sin(5 * ph + 1.1);
            double pan = (v + 1) / 4.0;
            l += s * (1.0 - pan);
            r += s * pan;
        }
        /* a high hat every quarter note */
        double hh = 0.0;
        size_t q = (size_t)(rate * 0.125);
        double t_q = (double)(i % q) / rate;
        hh = urand() * exp(-t_q / 0.01) * 0.15;
        double bed = urand() * 0.002;
        pcm[2 * i] = clip24((l * env * 0.22 + hh + bed) * FULL);
        pcm[2 * i + 1] = clip24((r * env * 0.22 + hh * 0.7 + bed) * FULL);
        if (to16) {
            pcm[2 * i] = round16(pcm[2 * i]);
            pcm[2 * i + 1] = round16(pcm[2 * i + 1]);
        }
    }
}

static void gen_attack(int32_t *pcm, size_t frames, double rate)
{
    size_t next = (size_t)(rate * 0.05);
    size_t start = 0;
    int click = 0;
    for (size_t i = 0; i < frames; i++) {
        if (i == next) {
            start = i;
            click = (rng() % 4) == 0;
            next = i + (size_t)(rate * (0.11 + 0.15 * (double)(rng() % 1000) / 1000.0));
        }
        double tone = 0.03 * sin(2.0 * M_PI * 440.0 * (double)i / rate);
        double t = (double)(i - start) / rate;
        double burst = 0.0;
        if (i >= start && start > 0) {
            double env = (1.0 - exp(-t / 0.0004)) * exp(-t / 0.018);
            burst = urand() * env * 0.9;
        }
        double l = tone + burst;
        double r = tone + burst * 0.8;
        if (click && i == start) {
            l = 0.95;
            r = -0.95;
        }
        pcm[2 * i] = clip24(l * FULL);
        pcm[2 * i + 1] = clip24(r * FULL);
    }
}

static void gen_noise(int32_t *pcm, size_t frames)
{
    for (size_t i = 0; i < frames; i++) {
        double a = urand() * 0.5, b = urand() * 0.5;
        int part = (int)(i * 3 / frames);
        pcm[2 * i] = clip24(a * FULL);
        pcm[2 * i + 1] = clip24((part == 0 ? b : part == 1 ? a : -a) * FULL);
    }
}

static void gen_sweep(int32_t *pcm, size_t frames, double rate)
{
    const double f0 = 20.0, f1 = rate / 2.0;
    const double dur = (double)frames / rate;
    const double k = log(f1 / f0);
    const size_t lag = 37;
    for (size_t i = 0; i < frames; i++) {
        double t = (double)i / rate;
        double ph = 2.0 * M_PI * f0 * dur / k * (exp(t / dur * k) - 1.0);
        double tr = i >= lag ? (double)(i - lag) / rate : 0.0;
        double phr = 2.0 * M_PI * f0 * dur / k * (exp(tr / dur * k) - 1.0);
        pcm[2 * i] = clip24(0.5 * sin(ph) * FULL);
        pcm[2 * i + 1] = clip24(0.5 * sin(phr) * FULL);
    }
}

static void gen_edge(int32_t *pcm, size_t frames, double rate)
{
    const size_t seg = (size_t)(rate * 0.25);
    for (size_t i = 0; i < frames; i++) {
        size_t s = (i / seg) % 6;
        size_t j = i % seg;
        double l = 0.0, r = 0.0;
        switch (s) {
        case 0: l = ((j / 50) & 1) ? 1.0 : -1.0; r = ((j / 7) & 1) ? 1.0 : -1.0; break;
        case 1: l = (j & 1) ? 1.0 : -1.0; r = -l; break;
        case 2: l = r = (j == seg - 100) ? 1.0 : 0.0; break;
        case 3: l = 0.7; r = -0.7; break;
        case 4: l = urand(); r = urand(); break;
        default: l = (j < seg / 2) ? 1.0 : -1.0; r = 0.0; break;
        }
        pcm[2 * i] = clip24(l * FULL);
        pcm[2 * i + 1] = clip24(r * FULL);
    }
}

static void gen_impulse(int32_t *pcm, size_t frames, double rate)
{
    const size_t every = (size_t)(rate * 0.5);
    memset(pcm, 0, frames * 2 * sizeof(*pcm));
    for (size_t i = every / 3; i < frames; i += every) {
        pcm[2 * i] = (int32_t)(FULL * 0.5);
        pcm[2 * i + 1] = (int32_t)(FULL * 0.5);
    }
}

int main(int argc, char **argv)
{
    if (argc != 5) {
        fprintf(stderr, "usage: %s <signal> <rate> <seconds> <out.s32le>\n", argv[0]);
        return 2;
    }
    const char *sig = argv[1];
    double rate = atof(argv[2]);
    double secs = atof(argv[3]);
    size_t frames = (size_t)(rate * secs);
    frames = (frames + 1023) / 1024 * 1024;
    int32_t *pcm = calloc(frames * 2, sizeof(*pcm));
    if (pcm == NULL || rate <= 0) {
        return 1;
    }
    if (strcmp(sig, "music") == 0) {
        gen_music(pcm, frames, rate, 0);
    } else if (strcmp(sig, "music16") == 0) {
        gen_music(pcm, frames, rate, 1);
    } else if (strcmp(sig, "attack") == 0) {
        gen_attack(pcm, frames, rate);
    } else if (strcmp(sig, "noise") == 0) {
        gen_noise(pcm, frames);
    } else if (strcmp(sig, "sweep") == 0) {
        gen_sweep(pcm, frames, rate);
    } else if (strcmp(sig, "edge") == 0) {
        gen_edge(pcm, frames, rate);
    } else if (strcmp(sig, "impulse") == 0) {
        gen_impulse(pcm, frames, rate);
    } else {
        fprintf(stderr, "unknown signal %s\n", sig);
        return 2;
    }
    FILE *f = fopen(argv[4], "wb");
    if (f == NULL) {
        perror(argv[4]);
        return 1;
    }
    for (size_t i = 0; i < frames * 2; i++) {
        uint32_t v = (uint32_t)pcm[i];
        unsigned char b[4] = { (unsigned char)v, (unsigned char)(v >> 8), (unsigned char)(v >> 16), (unsigned char)(v >> 24) };
        if (fwrite(b, 1, 4, f) != 4) {
            perror("fwrite");
            return 1;
        }
    }
    if (fclose(f) != 0) {
        return 1;
    }
    printf("%s: %zu stereo frames at %.0f Hz\n", sig, frames, rate);
    free(pcm);
    return 0;
}
