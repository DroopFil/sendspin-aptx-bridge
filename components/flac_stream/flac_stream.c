/*
 * Streaming (windowed) FLAC frame decoder; see include/flac_stream.h.
 *
 * The bit reader follows the bit-stream primitives of micro-flac
 * (src/bit_reader.h: a word-wide bit buffer refilled from big-endian bytes,
 * Rice codes read with a leading-zero count), so that residuals decode to
 * the same values, malformed input included:
 *
 *   Copyright 2026 Kevin Ahrendt
 *   Licensed under the Apache License, Version 2.0 (the "License"); you may
 *   not use this file except in compliance with the License. You may obtain
 *   a copy of the License at http://www.apache.org/licenses/LICENSE-2.0
 *   Unless required by applicable law or agreed to in writing, software
 *   distributed under the License is distributed on an "AS IS" BASIS,
 *   WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *   See the License for the specific language governing permissions and
 *   limitations under the License.
 *
 * The frame header checks are those of micro-flac's parse_frame_header(),
 * and the subframe checks those of its decoder, so a frame this decoder
 * accepts is one the library accepts, with the same samples. Those parts
 * are modified for this decoder; the licence text is LICENSE at the root
 * of this repository.
 */

#include "flac_stream.h"

#include <string.h>

#include "flac_stream_priv.h"

#define H FLAC_STREAM_HISTORY
#define BB_BITS ((uint32_t)(sizeof(flac_stream_bb_t) * 8u))
#define BB_BYTES ((uint32_t)sizeof(flac_stream_bb_t))

#if defined(FLAC_STREAM_BB_IS32)
#define BB_CLZ(x) ((uint32_t)__builtin_clz(x))
#else
#define BB_CLZ(x) ((uint32_t)__builtin_clzll(x))
#endif

#if defined(__GNUC__)
#define FS_HOT __attribute__((hot))
#define FS_LIKELY(x) __builtin_expect(!!(x), 1)
#define FS_UNLIKELY(x) __builtin_expect(!!(x), 0)
#else
#define FS_HOT
#define FS_LIKELY(x) (x)
#define FS_UNLIKELY(x) (x)
#endif

enum { SF_CONSTANT, SF_VERBATIM, SF_FIXED, SF_LPC };


/* Stage timing. */
flac_stream_prof_t flac_stream_prof;
#if defined(FLAC_STREAM_PROFILE) && defined(__XTENSA__)
static inline uint32_t fs_ccount(void)
{
    uint32_t c;
    __asm__ volatile("rsr %0, ccount" : "=a"(c));
    return c;
}
#define PROF_T(v) const uint32_t v = fs_ccount()
#define PROF_ADD(field, t0) (flac_stream_prof.field += fs_ccount() - (t0))
#define PROF_N(field, n) (flac_stream_prof.field += (n))
#elif defined(FLAC_STREAM_PROFILE)
/* counts only (host) */
#define PROF_T(v) (void)0
#define PROF_ADD(field, t0) (void)0
#define PROF_N(field, n) (flac_stream_prof.field += (n))
#else
#define PROF_T(v) (void)0
#define PROF_ADD(field, t0) (void)0
#define PROF_N(field, n) (void)0
#endif

enum { CH_INDEPENDENT_MAX = 7, CH_LEFT_SIDE = 8, CH_RIGHT_SIDE = 9, CH_MID_SIDE = 10 };

/* RFC 9639 tables, as micro-flac's flac_format.h has them. */
static const uint16_t BLOCK_SIZES[16] = { 0, 192, 576, 1152, 2304, 4608, 0, 0,
                                          256, 512, 1024, 2048, 4096, 8192, 16384, 32768 };
static const uint32_t SAMPLE_RATES[11] = { 88200, 176400, 192000, 8000, 16000, 22050,
                                           24000, 32000, 44100, 48000, 96000 };
static const uint8_t BPS_CODES[8] = { 0, 8, 12, 0, 16, 20, 24, 32 };

/* Fixed predictors as LPC coefficients, oldest sample's first (micro-flac's layout). */
static const int16_t FIXED1[] = { 1 };
static const int16_t FIXED2[] = { -1, 2 };
static const int16_t FIXED3[] = { 1, -3, 3 };
static const int16_t FIXED4[] = { -1, 4, -6, 4 };
static const int16_t *const FIXED[5] = { NULL, FIXED1, FIXED2, FIXED3, FIXED4 };

/* --- CRC (only when checking is enabled) --------------------------------- */

static uint8_t crc8(const uint8_t *p, size_t n)
{
    uint32_t c = 0;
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
    uint32_t c = 0;
    for (size_t i = 0; i < n; i++) {
        c ^= (uint32_t)p[i] << 8;
        for (int k = 0; k < 8; k++) {
            c = (c & 0x8000u) ? ((c << 1) ^ 0x8005u) : (c << 1);
        }
        c &= 0xFFFFu;
    }
    return (uint16_t)c;
}

/* --- Bit reader ------------------------------------------------------------ */

/*
 * The buffer holds its unread bits at the top (most significant first),
 * zeros below them: a Rice code's unary part is then the buffer's own
 * leading-zero count, without a shift per code, and an empty buffer is 0.
 */

/* `v` shifted left by k bits, 0 <= k <= BB_BITS. */
static inline flac_stream_bb_t bb_shl(flac_stream_bb_t v, uint32_t k)
{
    return k < BB_BITS ? (flac_stream_bb_t)(v << k) : 0;
}

/* The top k bits of `v` as a number, 1 <= k <= BB_BITS. */
static inline flac_stream_bb_t bb_top(flac_stream_bb_t v, uint32_t k)
{
    return v >> (BB_BITS - k);
}

static inline void br_init(flac_stream_br_t *b, const uint8_t *p, const uint8_t *end)
{
    b->bits = 0;
    b->nbits = 0;
    b->p = p;
    b->end = end;
}

/* Loads the next word, or the bytes up to the next word boundary, or the
 * bytes that are left, replacing the buffer (the caller has taken out its
 * unread bits). False: no byte left. */
static inline bool br_load(flac_stream_bb_t *bits, uint32_t *nbits, const uint8_t **pp, const uint8_t *end)
{
    const uint8_t *p = *pp;
    size_t left = (size_t)(end - p);
#if defined(FLAC_STREAM_BB_IS32)
    /* aligned words (one load and a byte swap) once the first bytes are in */
    if (FS_LIKELY(left >= BB_BYTES && ((uintptr_t)p & 3u) == 0)) {
        typedef uint32_t __attribute__((may_alias, aligned(4))) word_t;
        *bits = __builtin_bswap32(*(const word_t *)(const void *)p);
        *pp = p + BB_BYTES;
        *nbits = BB_BITS;
        return true;
    }
    if (left >= BB_BYTES) {
        left = 4u - ((uintptr_t)p & 3u);
    }
#else
    if (FS_LIKELY(left >= BB_BYTES)) {
        uint64_t v;
        memcpy(&v, p, 8);
        *bits = __builtin_bswap64(v);
        *pp = p + BB_BYTES;
        *nbits = BB_BITS;
        return true;
    }
#endif
    if (left == 0) {
        return false;
    }
    flac_stream_bb_t v = 0;
    for (size_t i = 0; i < left; i++) {
        v = (v << 8) | p[i];
    }
    *bits = (flac_stream_bb_t)(v << (BB_BITS - (uint32_t)left * 8u));
    *pp = p + left;
    *nbits = (uint32_t)left * 8u;
    return true;
}

/* Bytes the reader can still load. */
static inline size_t br_left(const flac_stream_br_t *b)
{
    return (size_t)(b->end - b->p);
}

/* An unsigned field of 0..32 bits; on running out of input sets *bad. */
static inline uint32_t br_read(flac_stream_br_t *b, uint32_t k, bool *bad)
{
    if (k == 0) {
        return 0;
    }
    if (FS_LIKELY(k <= b->nbits)) {
        const uint32_t r = (uint32_t)bb_top(b->bits, k);
        b->bits = bb_shl(b->bits, k);
        b->nbits -= k;
        return r;
    }
    const uint32_t need = k - b->nbits;
    if (br_left(b) * 8u < need) {
        /* a short load can bring fewer bits than are left: count them all */
        *bad = true;
        return 0;
    }
    uint32_t r = b->nbits ? (uint32_t)bb_top(b->bits, b->nbits) : 0u;
    b->bits = 0;
    b->nbits = 0;
    uint32_t got = 0;
    while (got < need) {
        const uint32_t want = need - got;
        if (b->nbits == 0) {
            br_load(&b->bits, &b->nbits, &b->p, b->end);
        }
        const uint32_t take = want < b->nbits ? want : b->nbits;
        r = (uint32_t)(take < 32u ? (r << take) : 0u) | (uint32_t)bb_top(b->bits, take);
        b->bits = bb_shl(b->bits, take);
        b->nbits -= take;
        got += take;
    }
    return r;
}

/* A two's complement field of 1..32 bits. */
static inline int32_t br_read_s32(flac_stream_br_t *b, uint32_t k, bool *bad)
{
    const uint32_t v = br_read(b, k, bad);
    if (k >= 32u) {
        return (int32_t)v;
    }
    const uint32_t sign = 1u << (k - 1u);
    return (int32_t)((v ^ sign) - sign);
}

/* A two's complement field of 1..33 bits (the 33-bit side channel). */
static inline int64_t br_read_s64(flac_stream_br_t *b, uint32_t k, bool *bad)
{
    if (k <= 32u) {
        return br_read_s32(b, k, bad);
    }
    const uint32_t hi = br_read(b, k - 32u, bad);
    const uint32_t lo = br_read(b, 32u, bad);
    uint64_t v = ((uint64_t)hi << 32) | lo;
    const uint64_t sign = (uint64_t)1 << (k - 1u);
    return (int64_t)((v ^ sign) - sign);
}

static bool br_skip(flac_stream_br_t *b, uint64_t n)
{
    if (n <= b->nbits) {
        b->bits = bb_shl(b->bits, (uint32_t)n);
        b->nbits -= (uint32_t)n;
        return true;
    }
    n -= b->nbits;
    b->bits = 0;
    b->nbits = 0;
    const uint64_t bytes = n / 8u;
    if (bytes > (uint64_t)(b->end - b->p)) {
        return false;
    }
    b->p += bytes;
    if (n % 8u) {
        bool bad = false;
        (void)br_read(b, (uint32_t)(n % 8u), &bad);
        return !bad;
    }
    return true;
}

/* Bits read from `start` so far. */
static inline size_t br_pos(const flac_stream_br_t *b, const uint8_t *start)
{
    return (size_t)(b->p - start) * 8u - b->nbits;
}

/* --- Residuals ------------------------------------------------------------- */

/*
 * The one Rice loop: `count` codes with parameter `param` (< 31), each
 * handed to PUT(r) as its signed value r. PUT may refuse a value
 * (evaluates to false): the loop then stops before that code. The reader
 * is held in locals so that it stays in registers across the loop.
 * Returns the codes taken; *bad: the input ended (the reader is then left
 * where it was).
 *
 * Common path: the unary part and the stop bit are in the buffer (it is
 * not 0) and so are the `param` bits after them; the slow paths load.
 */
#define FS_RICE_FN(NAME, T, PUT)                                                                       \
    static FS_HOT uint32_t NAME(flac_stream_br_t *b, T *dst, uint32_t count, uint32_t param,          \
                                flac_stream_store_t *sx, bool *bad)                                  \
    {                                                                                                \
        flac_stream_bb_t bits = b->bits;                                                             \
        uint32_t n = b->nbits;                                                                       \
        const uint8_t *p = b->p;                                                                     \
        const uint8_t *const end = b->end;                                                           \
        const uint32_t one = 1u << param;                                                            \
        uint32_t i = 0;                                                                              \
        for (; i < count; i++) {                                                                     \
            const flac_stream_bb_t ob = bits;                                                        \
            const uint32_t on = n;                                                                   \
            const uint8_t *const op = p;                                                             \
            uint32_t q = 0;                                                                          \
            while (FS_UNLIKELY(bits == 0)) {                                                         \
                q += n;                                                                              \
                if (FS_UNLIKELY(!br_load(&bits, &n, &p, end))) {                                     \
                    *bad = true;                                                                     \
                    return i;                                                                        \
                }                                                                                    \
            }                                                                                        \
            const uint32_t lz = BB_CLZ(bits);                                                        \
            q += lz;                                                                                 \
            bits <<= lz; /* the stop bit on top */                                                   \
            uint32_t v;                                                                              \
            if (FS_LIKELY(n - lz > param)) {                                                         \
                /* stop bit and binary part: (1 << param) | bin */                                   \
                const uint32_t t = (uint32_t)(bits >> (BB_BITS - 1u - param));                       \
                bits = (flac_stream_bb_t)((bits << 1) << param);                                     \
                n -= lz + 1u + param;                                                                \
                v = (q << param) + t - one;                                                          \
            } else {                                                                                 \
                bits <<= 1;                                                                          \
                n -= lz + 1u;                                                                        \
                const uint32_t need = param - n;                                                     \
                if (FS_UNLIKELY((size_t)(end - p) * 8u < need)) {                                    \
                    *bad = true;                                                                     \
                    return i;                                                                        \
                }                                                                                    \
                uint32_t bin = n ? (uint32_t)bb_top(bits, n) : 0u;                                   \
                bits = 0;                                                                            \
                n = 0;                                                                               \
                uint32_t got = 0;                                                                    \
                while (got < need) {                                                                 \
                    if (n == 0) {                                                                    \
                        br_load(&bits, &n, &p, end);                                                 \
                    }                                                                                \
                    const uint32_t take = need - got < n ? need - got : n;                           \
                    bin = (bin << take) | (uint32_t)bb_top(bits, take);                              \
                    bits = bb_shl(bits, take);                                                       \
                    n -= take;                                                                       \
                    got += take;                                                                     \
                }                                                                                    \
                v = (q << param) | bin;                                                              \
            }                                                                                        \
            const int32_t r = (int32_t)((v >> 1) ^ (0u - (v & 1u)));                                 \
            if (FS_UNLIKELY(!(PUT))) {                                                               \
                bits = ob;                                                                           \
                n = on;                                                                              \
                p = op;                                                                              \
                break;                                                                               \
            }                                                                                        \
        }                                                                                            \
        (void)dst;                                                                                   \
        (void)sx;                                                                                    \
        b->bits = bits;                                                                              \
        b->nbits = n;                                                                                \
        b->p = p;                                                                                    \
        return i;                                                                                    \
    }

/* A residual into the store; false: no room for a wide value. */
static inline bool store_put(flac_stream_store_t *sx, int32_t r)
{
    if (FS_LIKELY(r > INT16_MIN && r <= INT16_MAX)) {
        sx->val[sx->n++] = (int16_t)r;
        return true;
    }
    if (sx->n_esc >= sx->esc_cap) {
        return false;
    }
    sx->val[sx->n++] = INT16_MIN;
    sx->esc[sx->n_esc++] = r;
    return true;
}

FS_RICE_FN(rice32, int32_t, (dst[i] = r, true))
FS_RICE_FN(rice64, int64_t, (dst[i] = r, true))
FS_RICE_FN(rice_skip, void, ((void)r, true))
FS_RICE_FN(rice_store, void, store_put(sx, r))

/* Starts the next partition: its parameter, and for an escape its sample size. */
static flac_stream_result_t part_next(flac_stream_res_t *r)
{
    if (r->parts_left == 0) {
        return FLAC_STREAM_ERR_FRAME;
    }
    bool bad = false;
    const uint32_t param = br_read(&r->br, r->param_bits, &bad);
    if (bad) {
        return FLAC_STREAM_NEED_MORE_DATA;
    }
    uint32_t n = r->part_size;
    if (r->first) {
        if (n < r->order) {
            return FLAC_STREAM_ERR_FRAME;
        }
        n -= r->order;
        r->first = false;
    }
    r->parts_left--;
    r->part_left = n;
    if (param < (1u << r->param_bits) - 1u) {
        r->escape = false;
        r->param = (uint8_t)param;
        return FLAC_STREAM_OK;
    }
    r->escape = true;
    r->escape_bits = (uint8_t)br_read(&r->br, 5, &bad);
    return bad ? FLAC_STREAM_NEED_MORE_DATA : FLAC_STREAM_OK;
}

/* The next `n` residuals of a subframe. */
#define FS_RESIDUALS_FN(NAME, T, RICE)                                                                 \
    static flac_stream_result_t NAME(flac_stream_res_t *r, T *dst, uint32_t n)                       \
    {                                                                                                \
        while (n > 0) {                                                                              \
            while (r->part_left == 0) {                                                              \
                const flac_stream_result_t e = part_next(r);                                         \
                if (e != FLAC_STREAM_OK) {                                                           \
                    return e;                                                                        \
                }                                                                                    \
            }                                                                                        \
            const uint32_t k = n < r->part_left ? n : r->part_left;                                  \
            if (!r->escape) {                                                                        \
                bool bad = false;                                                                    \
                (void)RICE(&r->br, dst, k, r->param, NULL, &bad);                                    \
                if (bad) {                                                                           \
                    return FLAC_STREAM_NEED_MORE_DATA;                                               \
                }                                                                                    \
            } else if (r->escape_bits == 0) {                                                        \
                for (uint32_t i = 0; i < k; i++) {                                                   \
                    dst[i] = 0;                                                                      \
                }                                                                                    \
            } else {                                                                                 \
                bool bad = false;                                                                    \
                for (uint32_t i = 0; i < k; i++) {                                                   \
                    dst[i] = br_read_s32(&r->br, r->escape_bits, &bad);                              \
                }                                                                                    \
                if (bad) {                                                                           \
                    return FLAC_STREAM_NEED_MORE_DATA;                                               \
                }                                                                                    \
            }                                                                                        \
            dst += k;                                                                                \
            n -= k;                                                                                  \
            r->part_left -= k;                                                                       \
        }                                                                                            \
        return FLAC_STREAM_OK;                                                                       \
    }

FS_RESIDUALS_FN(residuals32, int32_t, rice32)
FS_RESIDUALS_FN(residuals64, int64_t, rice64)

/* Steps over every partition of a residual not yet started; leaves the
 * cursor where the subframe ends. */
static flac_stream_result_t residuals_skip(flac_stream_res_t *r, flac_stream_store_t *sx, flac_stream_res_t *rest,
                                           bool *partial)
{
    for (;;) {
        if (r->part_left > 0) {
            PROF_N(skim_codes, r->part_left);
            if (sx != NULL) {
                uint32_t got = 0;
                bool bad = false;
                if (!r->escape) {
                    const uint32_t room = sx->cap - sx->n < r->part_left ? sx->cap - sx->n : r->part_left;
                    got = rice_store(&r->br, NULL, room, r->param, sx, &bad);
                } else {
                    while (got < r->part_left && sx->n < sx->cap) {
                        const flac_stream_br_t before = r->br;
                        const int32_t v = r->escape_bits ? br_read_s32(&r->br, r->escape_bits, &bad) : 0;
                        if (bad) {
                            break;
                        }
                        if (!store_put(sx, v)) {
                            r->br = before;
                            break;
                        }
                        got++;
                    }
                }
                if (bad) {
                    return FLAC_STREAM_NEED_MORE_DATA;
                }
                if (got < r->part_left) {
                    /* the store is full: the decode goes on from here in the
                     * input, and the skim steps over the rest */
                    r->part_left -= got;
                    *rest = *r;
                    *partial = true;
                    sx = NULL;
                    continue;
                }
            } else if (!r->escape) {
                bool bad = false;
                (void)rice_skip(&r->br, NULL, r->part_left, r->param, NULL, &bad);
                if (bad) {
                    return FLAC_STREAM_NEED_MORE_DATA;
                }
            } else if (!br_skip(&r->br, (uint64_t)r->part_left * r->escape_bits)) {
                return FLAC_STREAM_NEED_MORE_DATA;
            }
            r->part_left = 0;
        }
        if (r->parts_left == 0) {
            return FLAC_STREAM_OK;
        }
        const flac_stream_result_t e = part_next(r);
        if (e != FLAC_STREAM_OK) {
            return e;
        }
    }
}

/* --- Subframes ------------------------------------------------------------- */

/*
 * Parses a subframe's header up to its first residual partition (warm-up
 * samples, coefficients, coding method and partition order), leaving the
 * channel's residual cursor there and `b` after what was read.
 */
static flac_stream_result_t sub_parse(flac_stream_ch_t *c, flac_stream_br_t *b, uint32_t depth, uint32_t bs)
{
    bool bad = false;
    const uint32_t hdr = br_read(b, 8, &bad);
    if (bad) {
        return FLAC_STREAM_NEED_MORE_DATA;
    }
    const uint32_t type = (hdr >> 1) & 0x3Fu;
    uint32_t wasted = hdr & 1u;
    if (wasted) {
        for (;;) {
            const uint32_t bit = br_read(b, 1, &bad);
            if (bad) {
                return FLAC_STREAM_NEED_MORE_DATA;
            }
            if (bit) {
                break;
            }
            if (wasted >= depth) {
                return FLAC_STREAM_ERR_FRAME;
            }
            wasted++;
        }
    }
    if (wasted >= depth) {
        return FLAC_STREAM_ERR_FRAME;
    }
    const uint32_t sbps = depth - wasted;
    c->wasted = (uint8_t)wasted;
    c->sbps = (uint8_t)sbps;
    c->order = 0;
    c->res.order = 0;
    c->res.part_left = 0;
    c->res.parts_left = 0;

    if (type == 0) {
        c->type = SF_CONSTANT;
        c->warm[0] = c->wide ? br_read_s64(b, sbps, &bad) : br_read_s32(b, sbps, &bad);
        c->res.br = *b;
        return bad ? FLAC_STREAM_NEED_MORE_DATA : FLAC_STREAM_OK;
    }
    if (type == 1) {
        c->type = SF_VERBATIM;
        c->res.br = *b;
        return FLAC_STREAM_OK;
    }
    uint32_t order;
    if (type >= 8 && type <= 12) {
        c->type = SF_FIXED;
        order = type - 8u;
    } else if (type >= 32) {
        c->type = SF_LPC;
        order = type - 31u;
    } else {
        return FLAC_STREAM_ERR_FRAME;
    }
    if (order >= bs) {
        return FLAC_STREAM_ERR_FRAME;
    }
    c->order = (uint8_t)order;
    for (uint32_t i = 0; i < order; i++) {
        c->warm[i] = c->wide ? br_read_s64(b, sbps, &bad) : br_read_s32(b, sbps, &bad);
    }
    if (bad) {
        return FLAC_STREAM_NEED_MORE_DATA;
    }
    if (c->type == SF_FIXED) {
        c->cf = FIXED[order];
        c->lpc_shift = 0;
    } else {
        const uint32_t ps = br_read(b, 9, &bad);
        if (bad) {
            return FLAC_STREAM_NEED_MORE_DATA;
        }
        const uint32_t precision = (ps >> 5) + 1u;
        if (precision == 16) {
            return FLAC_STREAM_ERR_FRAME;
        }
        const uint32_t shift = ps & 0x1Fu;
        if (shift >= 16) { /* negative */
            return FLAC_STREAM_ERR_FRAME;
        }
        c->lpc_shift = (int32_t)shift;
        for (uint32_t i = 0; i < order; i++) {
            c->coefs[order - i - 1u] = (int16_t)br_read_s32(b, precision, &bad);
        }
        if (bad) {
            return FLAC_STREAM_NEED_MORE_DATA;
        }
        c->cf = c->coefs;
    }
    const uint32_t mo = br_read(b, 6, &bad);
    if (bad) {
        return FLAC_STREAM_NEED_MORE_DATA;
    }
    const uint32_t method = mo >> 4;
    if (method >= 2) {
        return FLAC_STREAM_ERR_FRAME;
    }
    const uint32_t po = mo & 0xFu;
    const uint32_t nparts = 1u << po;
    if (bs % nparts != 0) {
        return FLAC_STREAM_ERR_FRAME;
    }
    c->res.param_bits = (uint8_t)(method ? 5 : 4);
    c->res.part_size = bs >> po;
    c->res.parts_left = nparts;
    c->res.first = true;
    c->res.order = (uint8_t)order;
    c->res.br = *b;
    return FLAC_STREAM_OK;
}

/* Steps over the rest of a parsed subframe: `b` ends where the next one starts. */
static flac_stream_result_t sub_skip(flac_stream_ch_t *c, flac_stream_br_t *b, uint32_t bs,
                                     flac_stream_store_t *sx)
{
    if (c->type == SF_CONSTANT) {
        *b = c->res.br;
        return FLAC_STREAM_OK;
    }
    if (c->type == SF_VERBATIM) {
        *b = c->res.br;
        return br_skip(b, (uint64_t)bs * c->sbps) ? FLAC_STREAM_OK : FLAC_STREAM_NEED_MORE_DATA;
    }
    flac_stream_res_t r = c->res;
    flac_stream_res_t rest;
    bool partial = false;
    if (sx != NULL) {
        sx->n = 0;
        sx->n_esc = 0;
    }
    const flac_stream_result_t e = residuals_skip(&r, sx, &rest, &partial);
    *b = r.br;
    if (sx != NULL && e == FLAC_STREAM_OK) {
        /* the first sx->n residuals come from the store, the rest (if
         * the store filled up) from the input where it stopped */
        c->stored = true;
        c->store_pos = 0;
        c->esc_pos = 0;
        if (partial) {
            c->res = rest;
        }
    }
    return e;
}

/*
 * Samples [s, s + n) of a channel, without the wasted-bits shift, into its
 * window (buf + H); the predictor's history is kept in front of it.
 */
#define FS_WINDOW_FN(NAME, T, BUF, RESIDUALS, RESTORE, READ)                                           \
    static flac_stream_result_t NAME(flac_stream_ch_t *c, const flac_stream_store_t *sx, uint32_t s, \
                                     uint32_t n)                                                     \
    {                                                                                                \
        T *const w = c->BUF + H;                                                                     \
        if (c->type == SF_CONSTANT) {                                                                \
            const T v = (T)c->warm[0];                                                               \
            for (uint32_t i = 0; i < n; i++) {                                                       \
                w[i] = v;                                                                            \
            }                                                                                        \
            return FLAC_STREAM_OK;                                                                   \
        }                                                                                            \
        if (c->type == SF_VERBATIM) {                                                                \
            bool bad = false;                                                                        \
            for (uint32_t i = 0; i < n; i++) {                                                       \
                w[i] = (T)READ(&c->res.br, c->sbps, &bad);                                           \
            }                                                                                        \
            return bad ? FLAC_STREAM_NEED_MORE_DATA : FLAC_STREAM_OK;                                \
        }                                                                                            \
        const uint32_t order = c->order;                                                             \
        uint32_t j = 0;                                                                              \
        while (s + j < order && j < n) {                                                             \
            w[j] = (T)c->warm[s + j];                                                                \
            j++;                                                                                     \
        }                                                                                            \
        PROF_T(t0);                                                                                  \
        if (j < n) {                                                                                 \
            if (c->stored && c->store_pos < sx->n) {                                                 \
                const uint32_t k = sx->n - c->store_pos < n - j ? sx->n - c->store_pos : n - j;      \
                const int16_t *v = sx->val + c->store_pos;                                           \
                const int32_t *x = sx->esc;                                                          \
                uint32_t ep = c->esc_pos;                                                            \
                for (uint32_t i = j; i < j + k; i++) {                                               \
                    const int16_t r = *v++;                                                          \
                    w[i] = FS_LIKELY(r != INT16_MIN) ? (T)r : (T)x[ep++];                            \
                }                                                                                    \
                c->store_pos += k;                                                                   \
                c->esc_pos = ep;                                                                     \
                j += k;                                                                              \
            }                                                                                        \
            if (j < n) {                                                                             \
                const flac_stream_result_t e = RESIDUALS(&c->res, w + j, n - j);                     \
                if (e != FLAC_STREAM_OK) {                                                           \
                    return e;                                                                        \
                }                                                                                    \
            }                                                                                        \
        }                                                                                            \
        PROF_ADD(residual, t0);                                                                      \
        if (order > 0) {                                                                             \
            PROF_T(t1);                                                                              \
            if (s + n > order) {                                                                     \
                const uint32_t first = s > order ? s : order;                                        \
                RESTORE(w + (first - s) - order, order + (s + n - first), c->sbps, c->cf, order,     \
                        c->lpc_shift, c->pk);                                                        \
            }                                                                                        \
            PROF_ADD(restore, t1);                                                                   \
            PROF_T(t2);                                                                              \
            memmove(w - order, w + n - order, order * sizeof(T));                                    \
            PROF_ADD(move, t2);                                                                      \
        }                                                                                            \
        return FLAC_STREAM_OK;                                                                       \
    }

FS_WINDOW_FN(window32, int32_t, buf, residuals32, flac_stream_restore32, br_read_s32)
FS_WINDOW_FN(window64, int64_t, wbuf, residuals64, flac_stream_restore64, br_read_s64)

/* --- Output ------------------------------------------------------------------ */

static inline void put_le(uint8_t *o, uint32_t v, uint32_t bytes)
{
    o[0] = (uint8_t)v;
    if (bytes > 1) {
        o[1] = (uint8_t)(v >> 8);
    }
    if (bytes > 2) {
        o[2] = (uint8_t)(v >> 16);
    }
    if (bytes > 3) {
        o[3] = (uint8_t)(v >> 24);
    }
}

/* Left (L) and right (R) of window sample I, by channel assignment. */
#define LR_INDEP(I, L, R)                                                                              \
    const uint32_t L = (uint32_t)a[I] << s0;                                                         \
    const uint32_t R = (uint32_t)b[I] << s1;
#define LR_LEFT_SIDE(I, L, R)                                                                          \
    const uint32_t L = (uint32_t)a[I] << s0;                                                         \
    const uint32_t R = L - ((uint32_t)b[I] << s1);
#define LR_RIGHT_SIDE(I, L, R)                                                                         \
    const uint32_t R = (uint32_t)b[I] << s1;                                                         \
    const uint32_t L = ((uint32_t)a[I] << s0) + R;
#define LR_MID_SIDE(I, L, R)                                                                           \
    const int32_t L##sd = (int32_t)((uint32_t)b[I] << s1);                                           \
    const uint32_t R = ((uint32_t)a[I] << s0) - (uint32_t)(L##sd >> 1);                              \
    const uint32_t L = R + (uint32_t)L##sd;
/* 32-bit stereo: the side channel is 33 bits wide (wa or wb). */
#define LR_LEFT_SIDE_W(I, L, R)                                                                        \
    const uint32_t L = (uint32_t)a[I] << s0;                                                         \
    const uint32_t R = L - (uint32_t)((uint64_t)wb[I] << s1);
#define LR_RIGHT_SIDE_W(I, L, R)                                                                       \
    const uint32_t R = (uint32_t)b[I] << s1;                                                         \
    const uint32_t L = (uint32_t)((uint64_t)wa[I] << s0) + R;
#define LR_MID_SIDE_W(I, L, R)                                                                         \
    const int64_t L##sd = (int64_t)((uint64_t)wb[I] << s1);                                          \
    const uint32_t R = ((uint32_t)a[I] << s0) - (uint32_t)(L##sd >> 1);                              \
    const uint32_t L = R + (uint32_t)L##sd;

/* Packed little-endian samples of BYTES bytes, shifted by `sh`. */
#define PACK_LOOP(LR, BYTES)                                                                           \
    for (uint32_t i = 0; i < n; i++) {                                                               \
        LR(i, l, r)                                                                                  \
        put_le(o, l << sh, BYTES);                                                                   \
        put_le(o + (BYTES), r << sh, BYTES);                                                         \
        o += 2 * (BYTES);                                                                            \
    }

#define PACK_ANY(LR)                                                                                   \
    switch (bytes) {                                                                                 \
    case 1: PACK_LOOP(LR, 1) break;                                                                  \
    case 2: PACK_LOOP(LR, 2) break;                                                                  \
    case 3: PACK_LOOP(LR, 3) break;                                                                  \
    default: PACK_LOOP(LR, 4) break;                                                                 \
    }

/* 24-bit stereo into a 4-byte aligned output: two frames per three words,
 * as micro-flac's write_samples_24bit_2ch_aligned() packs them. */
#define PACK_24_ALIGNED(LR)                                                                            \
    {                                                                                                \
        uint32_t *o32 = (uint32_t *)(void *)o;                                                       \
        uint32_t i = 0;                                                                              \
        for (; i + 1 < n; i += 2) {                                                                  \
            LR(i, l0, r0)                                                                            \
            LR(i + 1, l1, r1)                                                                        \
            o32[0] = (l0 & 0xFFFFFFu) | (r0 << 24);                                                  \
            o32[1] = ((r0 >> 8) & 0xFFFFu) | (l1 << 16);                                             \
            o32[2] = ((l1 >> 16) & 0xFFu) | (r1 << 8);                                               \
            o32 += 3;                                                                                \
        }                                                                                            \
        if (i < n) {                                                                                 \
            LR(i, l, r)                                                                              \
            put_le((uint8_t *)o32, l, 3);                                                            \
            put_le((uint8_t *)o32 + 3, r, 3);                                                        \
        }                                                                                            \
    }

#define PACK_STEREO(LR)                                                                                \
    if (fast24) {                                                                                    \
        PACK_24_ALIGNED(LR)                                                                          \
    } else {                                                                                         \
        PACK_ANY(LR)                                                                                 \
    }

static FS_HOT void pack(const flac_stream_t *d, uint8_t *o, uint32_t n, uint32_t assign)
{
    const uint32_t bytes = d->out_bytes;
    const uint32_t sh = d->out_shift;
    const flac_stream_ch_t *c0 = &d->ch[0];
    const uint32_t s0 = c0->wasted;
    const int32_t *a = c0->buf + H;
    if (d->fmt.channels == 1) {
        switch (bytes) {
        case 1:
            for (uint32_t i = 0; i < n; i++) {
                put_le(o + i, ((uint32_t)a[i] << s0) << sh, 1);
            }
            break;
        case 2:
            for (uint32_t i = 0; i < n; i++) {
                put_le(o + 2 * i, ((uint32_t)a[i] << s0) << sh, 2);
            }
            break;
        case 3:
            for (uint32_t i = 0; i < n; i++) {
                put_le(o + 3 * i, ((uint32_t)a[i] << s0) << sh, 3);
            }
            break;
        default:
            for (uint32_t i = 0; i < n; i++) {
                put_le(o + 4 * i, ((uint32_t)a[i] << s0) << sh, 4);
            }
            break;
        }
        return;
    }
    const flac_stream_ch_t *c1 = &d->ch[1];
    const uint32_t s1 = c1->wasted;
    const int32_t *b = c1->buf + H;
    const bool fast24 = bytes == 3 && sh == 0 && ((uintptr_t)o & 3u) == 0;
    if (c0->wide || c1->wide) {
        const int64_t *wa = c0->wbuf + H;
        const int64_t *wb = c1->wbuf + H;
        /* sh is 0 at 32 bits */
        if (assign == CH_LEFT_SIDE) {
            PACK_LOOP(LR_LEFT_SIDE_W, 4)
        } else if (assign == CH_RIGHT_SIDE) {
            PACK_LOOP(LR_RIGHT_SIDE_W, 4)
        } else {
            PACK_LOOP(LR_MID_SIDE_W, 4)
        }
        return;
    }
    switch (assign) {
    case CH_LEFT_SIDE: PACK_STEREO(LR_LEFT_SIDE) break;
    case CH_RIGHT_SIDE: PACK_STEREO(LR_RIGHT_SIDE) break;
    case CH_MID_SIDE: PACK_STEREO(LR_MID_SIDE) break;
    default: PACK_STEREO(LR_INDEP) break;
    }
}

/* --- Frame ------------------------------------------------------------------- */

/* The frame header's length from its first five bytes; 0: invalid coded number. */
static uint32_t header_length(const uint8_t *h)
{
    const uint32_t first = h[4];
    uint32_t ulen = 1;
    if ((first >= 0x80 && first < 0xC0) || first == 0xFF) {
        return 0;
    }
    if (first >= 0xC0) {
        ulen = 0;
        for (uint32_t m = first; m & 0x80u; m = (m << 1) & 0xFFu) {
            ulen++;
        }
        if (ulen == 7 && (h[1] & 1u) == 0) {
            return 0;
        }
    }
    const uint32_t bcode = h[2] >> 4;
    const uint32_t rcode = h[2] & 0x0Fu;
    const uint32_t bextra = bcode == 6 ? 1u : (bcode == 7 ? 2u : 0u);
    const uint32_t rextra = rcode == 12 ? 1u : ((rcode == 13 || rcode == 14) ? 2u : 0u);
    return 4u + ulen + bextra + rextra + 1u;
}

typedef struct {
    uint32_t block_size;
    uint32_t assign;
} frame_hdr_t;

static flac_stream_result_t header_parse(const flac_stream_t *d, const uint8_t *h, uint32_t hl, frame_hdr_t *f)
{
    if (h[2] == 0xFF || h[3] == 0xFF) {
        return FLAC_STREAM_ERR_FRAME;
    }
    const uint32_t bcode = h[2] >> 4;
    const uint32_t rcode = h[2] & 0x0Fu;
    if (bcode == 0) {
        return FLAC_STREAM_ERR_FRAME;
    }
    f->assign = h[3] >> 4;
    const uint32_t bpscode = (h[3] & 0x0Eu) >> 1;
    if (bpscode != 0 && (BPS_CODES[bpscode] == 0 || BPS_CODES[bpscode] != d->fmt.bits_per_sample)) {
        return FLAC_STREAM_ERR_FRAME;
    }
    uint32_t x = 4;
    /* coded number: continuation bytes must be 10xxxxxx */
    const uint32_t ulen = hl - 5u - (bcode == 6 ? 1u : (bcode == 7 ? 2u : 0u)) -
                          (rcode == 12 ? 1u : ((rcode == 13 || rcode == 14) ? 2u : 0u));
    for (uint32_t i = 5; i < 4u + ulen; i++) {
        if ((h[i] & 0xC0u) != 0x80u) {
            return FLAC_STREAM_ERR_FRAME;
        }
    }
    x += ulen;
    if (bcode == 6) {
        f->block_size = (uint32_t)h[x] + 1u;
        x += 1;
    } else if (bcode == 7) {
        f->block_size = (((uint32_t)h[x] << 8) | h[x + 1]) + 1u;
        x += 2;
    } else {
        f->block_size = BLOCK_SIZES[bcode];
    }
    uint32_t rate;
    if (rcode >= 1 && rcode <= 11) {
        rate = SAMPLE_RATES[rcode - 1];
    } else if (rcode == 0) {
        rate = d->fmt.sample_rate;
    } else if (rcode == 12) {
        rate = (uint32_t)h[x] * 1000u;
    } else if (rcode == 13) {
        rate = ((uint32_t)h[x] << 8) | h[x + 1];
    } else if (rcode == 14) {
        rate = (((uint32_t)h[x] << 8) | h[x + 1]) * 10u;
    } else {
        return FLAC_STREAM_ERR_FRAME;
    }
    if (d->crc_check && crc8(h, hl - 1u) != h[hl - 1u]) {
        return FLAC_STREAM_ERR_CRC;
    }
    uint32_t nch;
    if (f->assign <= CH_INDEPENDENT_MAX) {
        nch = f->assign + 1u;
    } else if (f->assign <= CH_MID_SIDE) {
        nch = 2;
    } else {
        return FLAC_STREAM_ERR_FRAME;
    }
    if (nch != d->fmt.channels || rate != d->fmt.sample_rate) {
        return FLAC_STREAM_ERR_FRAME;
    }
    if (f->block_size > d->fmt.max_block_size) {
        return FLAC_STREAM_ERR_FRAME;
    }
    return FLAC_STREAM_OK;
}

static FS_HOT flac_stream_result_t frame_begin(flac_stream_t *d, const uint8_t *in, size_t len, bool use_store)
{
    PROF_T(t_start);
    d->f_open = false;
    const uint32_t nch = d->fmt.channels;
    if (len < 5) {
        return FLAC_STREAM_NEED_MORE_DATA;
    }
    if (in[0] != 0xFF || (in[1] & 0xFEu) != 0xF8u) {
        return FLAC_STREAM_ERR_FRAME;
    }
    const uint32_t hl = header_length(in);
    if (hl == 0) {
        return FLAC_STREAM_ERR_FRAME;
    }
    if (len < hl) {
        return FLAC_STREAM_NEED_MORE_DATA;
    }
    frame_hdr_t f;
    flac_stream_result_t e = header_parse(d, in, hl, &f);
    if (e != FLAC_STREAM_OK) {
        return e;
    }
    const uint32_t bs = f.block_size;
    const uint32_t bps = d->fmt.bits_per_sample;
    const bool joint = f.assign >= CH_LEFT_SIDE;
    const uint32_t side = f.assign == CH_RIGHT_SIDE ? 0u : 1u;

    flac_stream_br_t br;
    br_init(&br, in + hl, in + len);
    for (uint32_t c = 0; c < nch; c++) {
        flac_stream_ch_t *ch = &d->ch[c];
        const bool is_side = joint && c == side;
        ch->wide = is_side && bps == 32;
        ch->stored = false;
        e = sub_parse(ch, &br, bps + (is_side ? 1u : 0u), bs);
        if (e != FLAC_STREAM_OK) {
            return e;
        }
        if (c + 1 < nch) {
            flac_stream_store_t *sx = NULL;
            if (use_store && (ch->type == SF_FIXED || ch->type == SF_LPC)) {
                sx = &d->store;
            }
            e = sub_skip(ch, &br, bs, sx);
            if (e != FLAC_STREAM_OK) {
                return e;
            }
        }
    }
    PROF_ADD(skim, t_start);
    PROF_ADD(total, t_start);
    d->f_in = in;
    d->f_len = len;
    d->f_bs = bs;
    d->f_at = 0;
    d->f_assign = (uint8_t)f.assign;
    d->f_open = true;
    return FLAC_STREAM_OK;
}

static FS_HOT flac_stream_result_t frame_next(flac_stream_t *d, uint8_t *out, uint32_t *frames)
{
    PROF_T(t_start);
    const uint32_t s = d->f_at;
    const uint32_t n = d->f_bs - s < d->window ? d->f_bs - s : d->window;
    for (uint32_t c = 0; c < d->fmt.channels; c++) {
        flac_stream_ch_t *ch = &d->ch[c];
        const flac_stream_result_t e = ch->wide ? window64(ch, &d->store, s, n) : window32(ch, &d->store, s, n);
        if (e != FLAC_STREAM_OK) {
            d->f_open = false;
            return e;
        }
    }
    PROF_T(tp);
    pack(d, out, n, d->f_assign);
    PROF_ADD(pack, tp);
    d->f_at = s + n;
    *frames = n;
    PROF_ADD(total, t_start);
    return FLAC_STREAM_OK;
}

static flac_stream_result_t frame_end(flac_stream_t *d, size_t *consumed)
{
    PROF_T(t_start);
    const uint32_t nch = d->fmt.channels;
    d->f_open = false;
    /* The last subframe ends the frame: byte alignment, then CRC-16. */
    const size_t end = (br_pos(&d->ch[nch - 1].res.br, d->f_in) + 7u) / 8u;
    if (end + 2u > d->f_len) {
        return FLAC_STREAM_NEED_MORE_DATA;
    }
    if (d->crc_check && crc16(d->f_in, end) != (((uint32_t)d->f_in[end] << 8) | d->f_in[end + 1])) {
        return FLAC_STREAM_ERR_CRC;
    }
    d->last_block_size = d->f_bs;
    d->last_assignment = d->f_assign;
    *consumed = end + 2u;
    PROF_N(frames, 1);
    PROF_N(stored_frames, d->ch[0].stored ? 1 : 0);
    PROF_N(store_full, d->ch[0].stored && d->store.n < d->f_bs - d->ch[0].order ? 1 : 0);
    PROF_ADD(total, t_start);
    return FLAC_STREAM_OK;
}

static FS_HOT flac_stream_result_t decode_frame(flac_stream_t *d, const uint8_t *in, size_t len, uint8_t *out,
                                                size_t *consumed, size_t *samples, bool use_store)
{
    flac_stream_result_t e = frame_begin(d, in, len, use_store);
    if (e != FLAC_STREAM_OK) {
        return e;
    }
    const size_t step = (size_t)d->fmt.channels * d->out_bytes;
    while (d->f_at < d->f_bs) {
        uint32_t n = 0;
        e = frame_next(d, out + (size_t)d->f_at * step, &n);
        if (e != FLAC_STREAM_OK) {
            return e;
        }
    }
    e = frame_end(d, consumed);
    if (e != FLAC_STREAM_OK) {
        return e;
    }
    *samples = (size_t)d->last_block_size * d->fmt.channels;
    return FLAC_STREAM_OK;
}

FS_HOT flac_stream_result_t flac_stream_decode(flac_stream_t *d, const uint8_t *in, size_t len, uint8_t *out,
                                               size_t out_size, size_t *consumed, size_t *samples)
{
    if (consumed == NULL || samples == NULL) {
        return FLAC_STREAM_ERR_ARG;
    }
    *consumed = 0;
    *samples = 0;
    if (d == NULL || !d->open || in == NULL || out == NULL) {
        return FLAC_STREAM_ERR_ARG;
    }
    if (out_size < (size_t)d->fmt.max_block_size * d->fmt.channels * d->out_bytes) {
        return FLAC_STREAM_ERR_OUTPUT_TOO_SMALL;
    }
    const bool store = (d->opts & FLAC_STREAM_OPT_STORE) != 0 && d->store.cap > 0;
    const flac_stream_result_t e = decode_frame(d, in, len, out, consumed, samples, store);
    if (e != FLAC_STREAM_OK) {
        *consumed = 0;
        *samples = 0;
    }
    return e;
}

flac_stream_result_t flac_stream_frame_begin(flac_stream_t *d, const uint8_t *in, size_t len, uint32_t *frames)
{
    if (frames == NULL) {
        return FLAC_STREAM_ERR_ARG;
    }
    *frames = 0;
    if (d == NULL || !d->open || in == NULL) {
        return FLAC_STREAM_ERR_ARG;
    }
    const bool store = (d->opts & FLAC_STREAM_OPT_STORE) != 0 && d->store.cap > 0;
    const flac_stream_result_t e = frame_begin(d, in, len, store);
    if (e == FLAC_STREAM_OK) {
        *frames = d->f_bs;
    }
    return e;
}

flac_stream_result_t flac_stream_frame_next(flac_stream_t *d, uint8_t *out, uint32_t *frames)
{
    if (frames == NULL) {
        return FLAC_STREAM_ERR_ARG;
    }
    *frames = 0;
    if (d == NULL || !d->open || !d->f_open || out == NULL) {
        return FLAC_STREAM_ERR_ARG;
    }
    if (d->f_at >= d->f_bs) {
        return FLAC_STREAM_OK;
    }
    return frame_next(d, out, frames);
}

flac_stream_result_t flac_stream_frame_end(flac_stream_t *d, size_t *consumed)
{
    if (consumed == NULL) {
        return FLAC_STREAM_ERR_ARG;
    }
    *consumed = 0;
    if (d == NULL || !d->open || !d->f_open || d->f_at < d->f_bs) {
        return FLAC_STREAM_ERR_ARG;
    }
    return frame_end(d, consumed);
}

/* --- Set-up ------------------------------------------------------------------ */

bool flac_stream_format_supported(const flac_stream_format_t *fmt)
{
    return fmt != NULL && (fmt->channels == 1 || fmt->channels == 2) && fmt->bits_per_sample >= 8 &&
           fmt->bits_per_sample <= 32 && fmt->sample_rate != 0 && fmt->max_block_size >= 1 &&
           fmt->max_block_size <= 65535;
}

static bool wide_side(const flac_stream_format_t *fmt)
{
    return fmt->channels == 2 && fmt->bits_per_sample == 32;
}

static uint32_t store_esc_cap(uint32_t store_samples)
{
    return store_samples ? store_samples / 4u + 8u : 0u;
}

/* The restore's split form (flac_stream_lpc.cpp) applies where the library
 * needs 64-bit arithmetic and the samples stay within 25 bits: 17 to 24 bits
 * per sample (the side channel one more). */
static bool split_restore(const flac_stream_format_t *fmt)
{
    return fmt->bits_per_sample > 16 && fmt->bits_per_sample <= 24;
}

size_t flac_stream_scratch_bytes_cfg(const flac_stream_format_t *fmt, const flac_stream_config_t *cfg)
{
    const uint32_t window = cfg->window ? cfg->window : FLAC_STREAM_WINDOW_DEFAULT;
    if (!flac_stream_format_supported(fmt) || window > 65535 || cfg->store_samples > 65535 ||
        (fmt->channels < 2 && cfg->store_samples > 0)) {
        return 0;
    }
    size_t n = (size_t)fmt->channels * (H + window) * sizeof(int32_t);
    if (wide_side(fmt)) {
        n += (H + window) * sizeof(int64_t);
    }
    if (split_restore(fmt)) {
        n += (H + window) * sizeof(uint32_t);
    }
    n += (size_t)store_esc_cap(cfg->store_samples) * sizeof(int32_t);
    n += ((size_t)cfg->store_samples * sizeof(int16_t) + 7u) & ~(size_t)7u;
    return n;
}

size_t flac_stream_scratch_bytes(const flac_stream_format_t *fmt, uint32_t window)
{
    if (window == 0) {
        return 0;
    }
    const flac_stream_config_t cfg = { window, 0 };
    return flac_stream_scratch_bytes_cfg(fmt, &cfg);
}

bool flac_stream_open(flac_stream_t *d, const flac_stream_format_t *fmt, uint32_t window, void *scratch,
                      size_t scratch_bytes, bool crc_check)
{
    const flac_stream_config_t cfg = { window, 0 };
    return flac_stream_open_cfg(d, fmt, &cfg, scratch, scratch_bytes, crc_check);
}

bool flac_stream_open_cfg(flac_stream_t *d, const flac_stream_format_t *fmt, const flac_stream_config_t *cfg,
                          void *scratch, size_t scratch_bytes, bool crc_check)
{
    if (d == NULL || cfg == NULL) {
        return false;
    }
    memset(d, 0, sizeof(*d));
    const uint32_t window = cfg->window ? cfg->window : FLAC_STREAM_WINDOW_DEFAULT;
    const size_t need = flac_stream_scratch_bytes_cfg(fmt, cfg);
    if (need == 0 || scratch == NULL || scratch_bytes < need || ((uintptr_t)scratch & 7u) != 0) {
        return false;
    }
    d->fmt = *fmt;
    d->window = window;
    d->out_bytes = (fmt->bits_per_sample + 7u) / 8u;
    d->out_shift = (fmt->bits_per_sample % 8u) ? 8u - fmt->bits_per_sample % 8u : 0u;
    d->crc_check = crc_check;
    uint8_t *p = (uint8_t *)scratch;
    int64_t *wbuf = NULL;
    if (wide_side(fmt)) {
        wbuf = (int64_t *)(void *)p;
        p += (H + window) * sizeof(int64_t);
    }
    for (uint32_t c = 0; c < fmt->channels; c++) {
        d->ch[c].buf = (int32_t *)(void *)p;
        d->ch[c].wbuf = wbuf;
        p += (H + window) * sizeof(int32_t);
    }
    if (split_restore(fmt)) {
        // one array for both channels: it holds the samples of one restore call only
        for (uint32_t c = 0; c < fmt->channels; c++) {
            d->ch[c].pk = (uint32_t *)(void *)p;
        }
        p += (H + window) * sizeof(uint32_t);
    }
    d->opts = 0;
    if (cfg->store_samples > 0) {
        d->store.esc = (int32_t *)(void *)p;
        d->store.esc_cap = store_esc_cap(cfg->store_samples);
        p += (size_t)d->store.esc_cap * sizeof(int32_t);
        d->store.val = (int16_t *)(void *)p;
        d->store.cap = cfg->store_samples;
        p += ((size_t)cfg->store_samples * sizeof(int16_t) + 7u) & ~(size_t)7u;
        d->opts |= FLAC_STREAM_OPT_STORE;
    }
    d->open = true;
    return true;
}

void flac_stream_close(flac_stream_t *d)
{
    if (d != NULL) {
        d->open = false;
    }
}
