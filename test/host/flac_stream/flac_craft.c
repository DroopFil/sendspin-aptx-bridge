/*
 * FLAC stream generator for the streaming decoder's tests; see flac_craft.h.
 */

#include "flac_craft.h"

#include <math.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

/* --- random numbers ---------------------------------------------------------- */

static uint64_t rng_next(uint64_t *s)
{
    uint64_t x = *s;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    *s = x;
    return x * 0x2545F4914F6CDD1DULL;
}

/* uniform in [lo, hi] */
static int64_t rnd(uint64_t *s, int64_t lo, int64_t hi)
{
    if (hi <= lo) {
        return lo;
    }
    return lo + (int64_t)(rng_next(s) % (uint64_t)(hi - lo + 1));
}

static bool chance(uint64_t *s, int percent)
{
    return rnd(s, 0, 99) < percent;
}

/* --- bit writer ---------------------------------------------------------------- */

typedef struct {
    uint8_t *b;
    size_t len;
    size_t cap;
    uint32_t nbit; /* bits used in b[len] when nonzero */
} bw_t;

static void bw_byte_room(bw_t *w)
{
    if (w->len + 2 > w->cap) {
        w->cap = w->cap ? w->cap * 2 : 4096;
        w->b = (uint8_t *)realloc(w->b, w->cap);
    }
}

static void bw_bit(bw_t *w, unsigned bit)
{
    bw_byte_room(w);
    if (w->nbit == 0) {
        w->b[w->len] = 0;
    }
    if (bit) {
        w->b[w->len] |= (uint8_t)(0x80u >> w->nbit);
    }
    if (++w->nbit == 8) {
        w->nbit = 0;
        w->len++;
    }
}

static void bw_bits(bw_t *w, uint64_t v, unsigned n)
{
    while (n > 0) {
        n--;
        bw_bit(w, (unsigned)((v >> n) & 1u));
    }
}

static void bw_zeros(bw_t *w, uint64_t n)
{
    while (n > 0 && w->nbit != 0) {
        bw_bit(w, 0);
        n--;
    }
    while (n >= 8) {
        bw_byte_room(w);
        w->b[w->len++] = 0;
        n -= 8;
    }
    while (n > 0) {
        bw_bit(w, 0);
        n--;
    }
}

static void bw_align(bw_t *w)
{
    while (w->nbit != 0) {
        bw_bit(w, 0);
    }
}

static void bw_bytes(bw_t *w, const uint8_t *p, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        bw_bits(w, p[i], 8);
    }
}

/* --- CRC --------------------------------------------------------------------- */

static uint8_t crc8(const uint8_t *p, size_t n)
{
    unsigned c = 0;
    for (size_t i = 0; i < n; i++) {
        c ^= p[i];
        for (int k = 0; k < 8; k++) {
            c = (c & 0x80u) ? ((c << 1) ^ 0x07u) : (c << 1);
        }
        c &= 0xFFu;
    }
    return (uint8_t)c;
}

static uint16_t crc16(const uint8_t *p, size_t n)
{
    unsigned c = 0;
    for (size_t i = 0; i < n; i++) {
        c ^= (unsigned)p[i] << 8;
        for (int k = 0; k < 8; k++) {
            c = (c & 0x8000u) ? ((c << 1) ^ 0x8005u) : (c << 1);
        }
        c &= 0xFFFFu;
    }
    return (uint16_t)c;
}

/* --- coding helpers ----------------------------------------------------------- */

static const uint16_t BLOCK_SIZES[16] = { 0, 192, 576, 1152, 2304, 4608, 0, 0,
                                          256, 512, 1024, 2048, 4096, 8192, 16384, 32768 };
static const uint32_t SAMPLE_RATES[11] = { 88200, 176400, 192000, 8000, 16000, 22050,
                                           24000, 32000, 44100, 48000, 96000 };
static const uint8_t BPS_CODES[8] = { 0, 8, 12, 0, 16, 20, 24, 32 };

static const int64_t FIXED_Q[5][4] = { { 0 }, { 1 }, { 2, -1 }, { 3, -3, 1 }, { 4, -6, 4, -1 } };

/* Bits of a two's complement field that holds every value of v[0..n). */
static unsigned signed_bits(const int64_t *v, size_t n)
{
    unsigned b = 0;
    for (size_t i = 0; i < n; i++) {
        int64_t x = v[i];
        unsigned need = 1;
        while (need < 64 && (x < -((int64_t)1 << (need - 1)) || x > ((int64_t)1 << (need - 1)) - 1)) {
            need++;
        }
        if (x != 0 && need > b) {
            b = need;
        }
        if (x == 0 && b == 0) {
            b = 0;
        }
    }
    return b;
}

static void write_coded_number(bw_t *w, uint64_t v)
{
    if (v < 0x80) {
        bw_bits(w, v, 8);
        return;
    }
    unsigned n = 2;
    while (n < 7 && v >= ((uint64_t)1 << (5 * n + 1))) {
        n++;
    }
    unsigned first = (0xFF00u >> n) & 0xFFu;
    if (n < 7) {
        first |= (unsigned)(v >> (6 * (n - 1)));
    }
    bw_bits(w, first, 8);
    for (unsigned i = 1; i < n; i++) {
        bw_bits(w, 0x80u | ((v >> (6 * (n - 1 - i))) & 0x3Fu), 8);
    }
}

typedef struct {
    craft_out_t *st;
    uint64_t *rng;
} ctx_t;

static bool fits_residual(int64_t r)
{
    return r > INT32_MIN && r <= INT32_MAX;
}

/* Residual r[0..n) of a predicted subframe, partitioned (partition 0 is
 * shorter by `order`). */
static void write_residual(ctx_t *c, bw_t *w, const int64_t *r, uint32_t bs, uint32_t order)
{
    uint64_t *s = c->rng;
    /* partition orders the block allows */
    unsigned valid[16];
    unsigned nv = 0;
    for (unsigned po = 0; po <= 15; po++) {
        if (bs % (1u << po) == 0 && (bs >> po) >= order) {
            valid[nv++] = po;
        }
    }
    unsigned po = valid[rnd(s, 0, nv - 1)];
    if (chance(s, 30)) {
        po = valid[nv - 1]; /* the largest, sometimes with an empty partition 0 */
    }
    int method = chance(s, 50) ? 1 : 0;
    const uint32_t nparts = 1u << po;
    /* params first, to pick the method that can code them */
    static uint32_t params[1u << 15];
    static int escape[1u << 15];
    static unsigned ebits[1u << 15];
    size_t at = 0;
    bool need_method1 = false;
    for (uint32_t p = 0; p < nparts; p++) {
        uint32_t cnt = (bs >> po) - (p == 0 ? order : 0);
        const int64_t *rp = r + at;
        uint64_t sum = 0;
        uint64_t umax = 0;
        for (uint32_t i = 0; i < cnt; i++) {
            uint64_t u = rp[i] >= 0 ? (uint64_t)rp[i] * 2u : (uint64_t)(-rp[i]) * 2u - 1u;
            sum += u;
            if (u > umax) {
                umax = u;
            }
        }
        uint32_t param = 0;
        if (cnt > 0) {
            uint64_t mean = sum / cnt;
            while (param < 30 && ((uint64_t)1 << (param + 1)) <= mean + 1) {
                param++;
            }
            param = (uint32_t)rnd(s, param > 2 ? param - 2 : 0, param + 2);
            /* keep the unary part short */
            while (param < 30 && (umax >> param) > 300) {
                param++;
            }
            if (param > 30) {
                param = 30;
            }
        }
        unsigned eb = signed_bits(rp, cnt);
        escape[p] = chance(s, 6) && eb <= 31;
        if (eb == 0 && cnt > 0 && chance(s, 50)) {
            escape[p] = 1;
        }
        ebits[p] = eb;
        params[p] = param;
        if (!escape[p] && param > 14) {
            need_method1 = true;
        }
        at += cnt;
    }
    if (need_method1) {
        method = 1;
    }
    bw_bits(w, (uint64_t)method, 2);
    bw_bits(w, po, 4);
    if (method) {
        c->st->n_method1++;
    }
    at = 0;
    for (uint32_t p = 0; p < nparts; p++) {
        uint32_t cnt = (bs >> po) - (p == 0 ? order : 0);
        const int64_t *rp = r + at;
        if (escape[p]) {
            bw_bits(w, method ? 0x1Fu : 0xFu, method ? 5 : 4);
            bw_bits(w, ebits[p], 5);
            c->st->n_escape++;
            if (ebits[p] == 0) {
                c->st->n_escape0++;
            }
            for (uint32_t i = 0; i < cnt; i++) {
                bw_bits(w, (uint64_t)rp[i] & ((ebits[p] ? ((uint64_t)1 << ebits[p]) : 1u) - 1u), ebits[p]);
            }
        } else {
            const uint32_t param = params[p];
            bw_bits(w, param, method ? 5 : 4);
            for (uint32_t i = 0; i < cnt; i++) {
                uint64_t u = rp[i] >= 0 ? (uint64_t)rp[i] * 2u : (uint64_t)(-rp[i]) * 2u - 1u;
                bw_zeros(w, u >> param);
                bw_bit(w, 1);
                bw_bits(w, u & (((uint64_t)1 << param) - 1u), param);
            }
        }
        at += cnt;
    }
}

/* One subframe of the coded channel x[0..bs) at `depth` bits. */
static void write_subframe(ctx_t *c, bw_t *w, const int64_t *x, uint32_t bs, unsigned depth)
{
    uint64_t *s = c->rng;
    /* wasted bits: up to the common trailing zeros */
    unsigned tz = depth - 1;
    for (uint32_t i = 0; i < bs && tz > 0; i++) {
        while (tz > 0 && (x[i] & (((int64_t)1 << tz) - 1)) != 0) {
            tz--;
        }
    }
    unsigned k = (tz > 0 && chance(s, 70)) ? (unsigned)rnd(s, 1, tz) : 0;
    unsigned sbps = depth - k;
    int64_t *y = (int64_t *)malloc(bs * sizeof(int64_t));
    int64_t *r = (int64_t *)malloc(bs * sizeof(int64_t));
    bool constant = true;
    for (uint32_t i = 0; i < bs; i++) {
        y[i] = x[i] >> k;
        if (y[i] != y[0]) {
            constant = false;
        }
    }
    if (k > 0) {
        c->st->n_wasted++;
    }
    const uint64_t vmask = sbps >= 64 ? ~(uint64_t)0 : (((uint64_t)1 << sbps) - 1u);
    /* header without its type, written once the type is settled */
    int kind; /* 0 constant, 1 verbatim, 2 fixed, 3 lpc */
    if (constant && chance(s, 80)) {
        kind = 0;
    } else {
        int roll = (int)rnd(s, 0, 99);
        kind = roll < 8 ? 1 : (roll < 45 ? 2 : 3);
    }
    unsigned order = 0;
    int64_t q[32];
    unsigned prec = 0, shift = 0;
    if (kind == 2) {
        order = (unsigned)rnd(s, 0, bs - 1 < 4 ? bs - 1 : 4);
        for (uint32_t i = order; i < bs; i++) {
            int64_t pred = 0;
            for (unsigned j = 0; j < order; j++) {
                pred += FIXED_Q[order][j] * y[i - 1 - j];
            }
            r[i - order] = y[i] - pred;
            if (!fits_residual(r[i - order])) {
                kind = 1;
                break;
            }
        }
    } else if (kind == 3) {
        if (bs < 2) {
            kind = 1;
        } else {
            unsigned maxo = bs - 1 < 32 ? bs - 1 : 32;
            order = chance(s, 30) ? (unsigned)rnd(s, maxo > 24 ? 24 : 1, maxo) : (unsigned)rnd(s, 1, maxo < 12 ? maxo : 12);
            unsigned f = (unsigned)rnd(s, 0, order < 4 ? order : 4);
            for (int attempt = 0; attempt < 8; attempt++) {
                shift = (unsigned)rnd(s, 0, attempt < 4 ? 15 : 4);
                int64_t nz = (int64_t)1 << (shift / 2);
                int64_t lo = 0, hi = 0;
                for (unsigned j = 0; j < order; j++) {
                    q[j] = (j < 4 ? FIXED_Q[f][j] : 0) * ((int64_t)1 << shift) + rnd(s, -nz, nz);
                    if (q[j] < lo) {
                        lo = q[j];
                    }
                    if (q[j] > hi) {
                        hi = q[j];
                    }
                }
                unsigned need = 1;
                while (need < 16 && (lo < -((int64_t)1 << (need - 1)) || hi > ((int64_t)1 << (need - 1)) - 1)) {
                    need++;
                }
                if (need > 15) {
                    continue;
                }
                prec = (unsigned)rnd(s, need, 15);
                bool ok = true;
                for (uint32_t i = order; i < bs && ok; i++) {
                    int64_t sum = 0;
                    for (unsigned j = 0; j < order; j++) {
                        sum += q[j] * y[i - 1 - j];
                    }
                    r[i - order] = y[i] - (sum >> shift);
                    ok = fits_residual(r[i - order]);
                }
                if (ok) {
                    break;
                }
                prec = 0;
            }
            if (prec == 0) {
                kind = 1;
            }
        }
    }
    if (kind == 1) {
        order = 0;
    }
    unsigned type = kind == 0 ? 0u : kind == 1 ? 1u : kind == 2 ? 8u + order : 31u + order;
    bw_bit(w, 0);
    bw_bits(w, type, 6);
    bw_bit(w, k > 0);
    if (k > 0) {
        bw_zeros(w, k - 1);
        bw_bit(w, 1);
    }
    switch (kind) {
    case 0:
        c->st->n_const++;
        bw_bits(w, (uint64_t)y[0] & vmask, sbps);
        break;
    case 1:
        c->st->n_verb++;
        for (uint32_t i = 0; i < bs; i++) {
            bw_bits(w, (uint64_t)y[i] & vmask, sbps);
        }
        break;
    case 2:
        c->st->n_fixed++;
        for (unsigned i = 0; i < order; i++) {
            bw_bits(w, (uint64_t)y[i] & vmask, sbps);
        }
        write_residual(c, w, r, bs, order);
        break;
    default:
        c->st->n_lpc++;
        if (order > c->st->max_order) {
            c->st->max_order = order;
        }
        for (unsigned i = 0; i < order; i++) {
            bw_bits(w, (uint64_t)y[i] & vmask, sbps);
        }
        bw_bits(w, prec - 1, 4);
        bw_bits(w, shift, 5);
        for (unsigned j = 0; j < order; j++) {
            bw_bits(w, (uint64_t)q[j] & ((1u << prec) - 1u), prec);
        }
        write_residual(c, w, r, bs, order);
        break;
    }
    free(y);
    free(r);
}

/* --- signal -------------------------------------------------------------------- */

static void gen_signal(uint64_t *s, int64_t *x, uint32_t n, unsigned bits, int kind, double *phase)
{
    const int64_t maxv = ((int64_t)1 << (bits - 1)) - 1;
    const int64_t minv = -((int64_t)1 << (bits - 1));
    double amp = (double)maxv * (double)rnd(s, 1, 100) / 100.0;
    double f = (double)rnd(s, 1, 2000) / 20000.0;
    int64_t v = rnd(s, minv / 2, maxv / 2);
    for (uint32_t i = 0; i < n; i++) {
        int64_t y;
        switch (kind) {
        case 0: /* tone and noise */
            y = (int64_t)(amp * 0.9 * sin(*phase)) + rnd(s, -(maxv >> 6), maxv >> 6);
            *phase += f;
            break;
        case 1: /* random walk */
            v += rnd(s, -(maxv >> 4) - 1, (maxv >> 4) + 1);
            y = v;
            break;
        case 2: /* full-scale noise */
            y = rnd(s, minv, maxv);
            break;
        case 3: /* constant */
            y = v;
            break;
        case 4: /* the extremes */
            y = (i & 1) ? maxv : minv;
            break;
        default: /* the lowest bits only */
            y = rnd(s, -3, 3);
            break;
        }
        if (y > maxv) {
            y = maxv;
        }
        if (y < minv) {
            y = minv;
        }
        x[i] = y;
    }
}

/* --- stream -------------------------------------------------------------------- */

int craft_stream(const craft_cfg_t *cfg, craft_out_t *out)
{
    memset(out, 0, sizeof(*out));
    uint64_t seed = cfg->seed * 0x9E3779B97F4A7C15ULL + 1;
    uint64_t *s = &seed;
    const unsigned bits = cfg->bits;
    const unsigned nch = cfg->channels;
    ctx_t c = { out, s };

    /* block sizes */
    uint32_t *sizes = (uint32_t *)malloc(cfg->frames * sizeof(uint32_t));
    uint32_t maxb = 0, minb = 0xFFFFFFFFu;
    size_t total = 0;
    for (uint32_t f = 0; f < cfg->frames; f++) {
        uint32_t bs = cfg->block_size;
        if (bs == 0) {
            int roll = (int)rnd(s, 0, 9);
            bs = roll < 3 ? (uint32_t)rnd(s, 1, 64) : (uint32_t)rnd(s, 1, cfg->max_block);
        } else if (f + 1 == cfg->frames && cfg->frames > 1 && chance(s, 50)) {
            bs = (uint32_t)rnd(s, 1, bs); /* a short last frame */
        }
        sizes[f] = bs;
        total += bs;
        if (bs > maxb) {
            maxb = bs;
        }
        if (bs < minb) {
            minb = bs;
        }
    }
    if (cfg->block_size != 0) {
        maxb = cfg->block_size;
        minb = cfg->block_size;
    }
    /* STREAMINFO's block sizes must be 16 or more (frames may be shorter) */
    if (maxb < 16) {
        maxb = 16;
    }
    if (minb < 16) {
        minb = 16;
    }
    out->max_block = maxb;
    out->samples = total;
    out->pcm = (int32_t *)malloc(total * nch * sizeof(int32_t) + 1);

    bw_t w = { 0 };
    bw_bytes(&w, (const uint8_t *)"fLaC", 4);
    bw_bits(&w, 0x80, 8); /* last metadata block, STREAMINFO */
    bw_bits(&w, 34, 24);
    bw_bits(&w, minb, 16);
    bw_bits(&w, maxb, 16);
    bw_bits(&w, 0, 24);
    bw_bits(&w, 0, 24);
    bw_bits(&w, cfg->sample_rate, 20);
    bw_bits(&w, nch - 1, 3);
    bw_bits(&w, bits - 1, 5);
    bw_bits(&w, total, 36);
    bw_zeros(&w, 128);
    out->audio_offset = w.len;

    int64_t *ch[8];
    int64_t *coded[8];
    for (unsigned i = 0; i < nch; i++) {
        ch[i] = (int64_t *)malloc((maxb + 1) * sizeof(int64_t));
        coded[i] = (int64_t *)malloc((maxb + 1) * sizeof(int64_t));
    }
    double phase[8] = { 0 };
    size_t at = 0;
    uint64_t sample_no = 0;
    for (uint32_t f = 0; f < cfg->frames; f++) {
        const uint32_t bs = sizes[f];
        int kind = (int)rnd(s, 0, 5);
        unsigned K = chance(s, 25) ? (unsigned)rnd(s, 1, bits - 1 < 8 ? bits - 1 : 8) : 0;
        for (unsigned i = 0; i < nch; i++) {
            if (i > 0 && chance(s, 10)) {
                memcpy(ch[i], ch[0], bs * sizeof(int64_t));
            } else {
                gen_signal(s, ch[i], bs, bits, i == 0 || chance(s, 50) ? kind : (int)rnd(s, 0, 5), &phase[i]);
            }
            if (K) {
                for (uint32_t j = 0; j < bs; j++) {
                    ch[i][j] = (ch[i][j] >> K) * ((int64_t)1 << K);
                }
            }
            for (uint32_t j = 0; j < bs; j++) {
                out->pcm[(at + j) * nch + i] = (int32_t)ch[i][j];
            }
        }
        unsigned assign = nch - 1;
        if (nch == 2) {
            assign = (unsigned)rnd(s, 0, 3);
            assign = assign == 0 ? 1 : 7 + assign;
        }
        out->n_assign[assign]++;
        unsigned depth[8];
        for (unsigned i = 0; i < nch; i++) {
            depth[i] = bits;
            memcpy(coded[i], ch[i], bs * sizeof(int64_t));
        }
        if (assign >= 8) {
            for (uint32_t j = 0; j < bs; j++) {
                int64_t l = ch[0][j], r = ch[1][j];
                if (assign == 8) {
                    coded[1][j] = l - r;
                } else if (assign == 9) {
                    coded[0][j] = l - r;
                } else {
                    coded[0][j] = (l + r) >> 1;
                    coded[1][j] = l - r;
                }
            }
            depth[assign == 9 ? 0 : 1]++;
        }

        /* frame header */
        const size_t hstart = w.len;
        const bool variable = cfg->block_size == 0;
        bw_bits(&w, variable ? 0xFFF9u : 0xFFF8u, 16);
        unsigned bcode = 0;
        for (unsigned i = 1; i < 16; i++) {
            if (i != 6 && i != 7 && BLOCK_SIZES[i] == bs) {
                bcode = i;
            }
        }
        if (bcode == 0 || chance(s, 15)) {
            bcode = bs <= 256 ? 6 : 7;
        }
        unsigned rcode = 0;
        if (cfg->rate_in_header) {
            for (unsigned i = 0; i < 11; i++) {
                if (SAMPLE_RATES[i] == cfg->sample_rate) {
                    rcode = i + 1;
                }
            }
            if (rcode == 0) {
                if (cfg->sample_rate % 1000 == 0 && cfg->sample_rate / 1000 <= 255) {
                    rcode = 12;
                } else if (cfg->sample_rate <= 65535) {
                    rcode = 13;
                } else if (cfg->sample_rate % 10 == 0 && cfg->sample_rate / 10 <= 65535) {
                    rcode = 14;
                }
            }
        }
        unsigned bpscode = 0;
        if (cfg->bps_in_header) {
            for (unsigned i = 1; i < 8; i++) {
                if (BPS_CODES[i] == bits) {
                    bpscode = i;
                }
            }
        }
        bw_bits(&w, bcode, 4);
        bw_bits(&w, rcode, 4);
        bw_bits(&w, assign, 4);
        bw_bits(&w, bpscode, 3);
        bw_bit(&w, 0);
        write_coded_number(&w, variable ? sample_no : f);
        if (bcode == 6) {
            bw_bits(&w, bs - 1, 8);
        } else if (bcode == 7) {
            bw_bits(&w, bs - 1, 16);
        }
        if (rcode == 12) {
            bw_bits(&w, cfg->sample_rate / 1000, 8);
        } else if (rcode == 13) {
            bw_bits(&w, cfg->sample_rate, 16);
        } else if (rcode == 14) {
            bw_bits(&w, cfg->sample_rate / 10, 16);
        }
        bw_bits(&w, crc8(w.b + hstart, w.len - hstart), 8);
        for (unsigned i = 0; i < nch; i++) {
            write_subframe(&c, &w, coded[i], bs, depth[i]);
        }
        bw_align(&w);
        bw_bits(&w, crc16(w.b + hstart, w.len - hstart), 16);
        at += bs;
        sample_no += bs;
    }
    for (unsigned i = 0; i < nch; i++) {
        free(ch[i]);
        free(coded[i]);
    }
    free(sizes);
    out->data = w.b;
    out->len = w.len;
    return 0;
}

void craft_free(craft_out_t *out)
{
    free(out->data);
    free(out->pcm);
    memset(out, 0, sizeof(*out));
}
