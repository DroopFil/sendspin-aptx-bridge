/*
 * Integer-only stereo test signal and CRC-32 for the LDAC tests, shared by
 * the host tests (test/host/ldac) and the on-device benchmark (test/bench):
 * the same code produces the same samples on the host and on the ESP32, so
 * the CRC of the encoded output can be compared between the two builds.
 * No floating point anywhere in this file.
 *
 * The signal repeats every 4 s:
 *   0-1 s  tones (left 1 kHz, right 3 kHz, -6 dBFS) over low-level noise
 *   1-2 s  rising chirp, 20 Hz to about 20 kHz, left and right in quadrature
 *   2-3 s  white noise at -12 dBFS, independent per channel
 *   3-4 s  a 440 Hz tone in 50 ms bursts with silence between, and two
 *          full-scale impulses
 * Samples are 24-bit values in int32_t; the 16-bit form is the 24-bit value
 * shifted right by 8.
 */

#ifndef LDAC_TESTSIG_H
#define LDAC_TESTSIG_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t rate;
    uint32_t n;        /* frames produced */
    uint32_t rng;
    uint32_t ph_l, ph_r, ph_c;
    uint32_t inc_c;
} ldac_testsig_t;

/* Phase increment of a tone of hz at rate (2^32 per period). */
static inline uint32_t ldac_testsig_inc(uint32_t hz, uint32_t rate)
{
    return (uint32_t)(((uint64_t)hz << 32) / rate);
}

/*
 * Sine of a 32-bit phase, as a 24-bit value (peak 2^23 - 1), from an odd
 * polynomial in fixed point on the first quadrant. Accurate to within about
 * 0.5 %, which is plenty for a test signal; what matters is that it is
 * exact integer arithmetic.
 */
static inline int32_t ldac_testsig_sin(uint32_t phase)
{
    uint32_t q = phase >> 30;               /* quadrant */
    uint32_t f = (phase >> 14) & 0xFFFFu;   /* position in the quadrant, Q16 */
    if (q & 1u) {
        f = 0x10000u - f;
    }
    /* x in [0, 1] (Q16) stands for x * pi/2; sin ~ x * (a - x^2 * (b - x^2 * c)) */
    int64_t x = f;
    int64_t x2 = (x * x) >> 16;
    int64_t p = 102943 - ((x2 * (42334 - ((x2 * 5222) >> 16))) >> 16);   /* Q16: pi/2, pi^3/48, pi^5/3840 */
    int64_t s = (x * p) >> 16;                                          /* Q16 */
    if (s > 0x10000) {
        s = 0x10000;
    }
    int32_t v = (int32_t)((s * 8388607) >> 16);
    return (q & 2u) ? -v : v;
}

static inline uint32_t ldac_testsig_rand(ldac_testsig_t *g)
{
    g->rng = g->rng * 1664525u + 1013904223u;
    return g->rng;
}

/* Signed noise with peak 2^(bits-1). */
static inline int32_t ldac_testsig_noise(ldac_testsig_t *g, unsigned bits)
{
    return (int32_t)(ldac_testsig_rand(g) >> (32 - bits)) - (int32_t)(1u << (bits - 1));
}

static inline void ldac_testsig_init(ldac_testsig_t *g, uint32_t rate)
{
    g->rate = rate;
    g->n = 0;
    g->rng = 0x2545F491u;
    g->ph_l = g->ph_r = g->ph_c = 0;
    g->inc_c = 0;
}

static inline int32_t ldac_testsig_clip24(int32_t v)
{
    return v > 8388607 ? 8388607 : v < -8388608 ? -8388608 : v;
}

/* Next stereo frame, 24-bit values. */
static inline void ldac_testsig_next(ldac_testsig_t *g, int32_t *l, int32_t *r)
{
    const uint32_t rate = g->rate;
    const uint32_t t = g->n % (4u * rate);   /* frame within the 4 s cycle */
    const uint32_t sec = t / rate;
    const uint32_t in_sec = t % rate;
    int32_t a = 0, b = 0;

    switch (sec) {
    case 0:
        g->ph_l += ldac_testsig_inc(1000, rate);
        g->ph_r += ldac_testsig_inc(3000, rate);
        a = ldac_testsig_sin(g->ph_l) / 2 + ldac_testsig_noise(g, 8);
        b = ldac_testsig_sin(g->ph_r) / 2 + ldac_testsig_noise(g, 8);
        break;
    case 1: {
        /* frequency rises linearly with time: 20 Hz + in_sec * (20000 - 20) / rate */
        uint32_t hz = 20u + (uint32_t)(((uint64_t)in_sec * 19980u) / rate);
        g->inc_c = ldac_testsig_inc(hz, rate);
        g->ph_c += g->inc_c;
        a = ldac_testsig_sin(g->ph_c) / 2;
        b = ldac_testsig_sin(g->ph_c + 0x40000000u) / 2;
        break;
    }
    case 2:
        a = ldac_testsig_noise(g, 22);
        b = ldac_testsig_noise(g, 22);
        break;
    default: {
        uint32_t burst = (in_sec * 20u) / rate;   /* 50 ms slots */
        if ((burst & 1u) == 0) {
            g->ph_l += ldac_testsig_inc(440, rate);
            a = ldac_testsig_sin(g->ph_l) - ldac_testsig_sin(g->ph_l) / 4;
            b = -a;
        }
        if (in_sec == rate / 3) {
            a = 8388607;
        } else if (in_sec == (2u * rate) / 3) {
            b = -8388608;
        }
        break;
    }
    }
    *l = ldac_testsig_clip24(a);
    *r = ldac_testsig_clip24(b);
    g->n++;
}

static inline void ldac_testsig_fill24(ldac_testsig_t *g, int32_t *pcm, size_t frames)
{
    for (size_t i = 0; i < frames; i++) {
        ldac_testsig_next(g, &pcm[2 * i], &pcm[2 * i + 1]);
    }
}

static inline void ldac_testsig_fill16(ldac_testsig_t *g, int16_t *pcm, size_t frames)
{
    for (size_t i = 0; i < frames; i++) {
        int32_t l, r;
        ldac_testsig_next(g, &l, &r);
        pcm[2 * i] = (int16_t)(l >> 8);
        pcm[2 * i + 1] = (int16_t)(r >> 8);
    }
}

/* CRC-32 (IEEE 802.3, reflected, as zlib's crc32()); start with crc = 0. */
static inline uint32_t ldac_testsig_crc32(uint32_t crc, const uint8_t *p, size_t len)
{
    crc = ~crc;
    while (len--) {
        crc ^= *p++;
        for (int k = 0; k < 8; k++) {
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
        }
    }
    return ~crc;
}

/*
 * Benchmark cases whose output CRC the host test ldac.bench_vectors prints
 * and the on-device benchmark compares: the CRC covers the first
 * LDAC_BENCH_CRC_FRAMES LDAC frames of a fresh encoder fed the signal above
 * from its start, at a fixed level (no level changes).
 */
#define LDAC_BENCH_CRC_FRAMES 3000u   /* 8 s at 48 kHz and at 96 kHz (frames of 256 samples) */

typedef struct {
    const char *name;
    uint32_t rate;
    uint8_t level;     /* ldac_enc_level_t */
    uint8_t bits;      /* 16 or 24 */
} ldac_bench_case_t;

#define LDAC_BENCH_CASES(X)          \
    X("ldac48hq_s24", 48000, 0, 24)  \
    X("ldac48sq_s24", 48000, 1, 24)  \
    X("ldac48mq_s24", 48000, 4, 24)  \
    X("ldac48hq_s16", 48000, 0, 16)  \
    X("ldac44hq_s24", 44100, 0, 24)  \
    X("ldac44sq_s16", 44100, 1, 16)  \
    X("ldac44mq_s16", 44100, 4, 16)

/*
 * The rest of the matrix of level (HQ, SQ, MQ) x rate x sample width: run
 * once per encoder variant (benchmark option BENCH_LDAC_MATRIX), not in the
 * default run.
 */
#define LDAC_BENCH_MATRIX_CASES(X)   \
    X("ldac48sq_s16", 48000, 1, 16)  \
    X("ldac48mq_s16", 48000, 4, 16)  \
    X("ldac44hq_s16", 44100, 0, 16)  \
    X("ldac44sq_s24", 44100, 1, 24)  \
    X("ldac44mq_s24", 44100, 4, 24)

/*
 * 88.2 and 96 kHz (frames of 256 samples), 24 bits: part of the default
 * run. The level decides the coded bandwidth above 24 kHz (HQ, SQ) and
 * MQ is the cheapest level.
 */
#define LDAC_BENCH_HIRES_CASES(X)    \
    X("ldac96hq_s24", 96000, 0, 24)  \
    X("ldac96sq_s24", 96000, 1, 24)  \
    X("ldac96mq_s24", 96000, 4, 24)  \
    X("ldac88hq_s24", 88200, 0, 24)  \
    X("ldac88sq_s24", 88200, 1, 24)

#endif /* LDAC_TESTSIG_H */
