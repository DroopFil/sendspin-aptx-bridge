/*
 * ldac.reset_equals_open: after ldac_enc_reset() the wrapper
 * produces the same frames as a newly opened encoder at the same level,
 * also when the level was changed before the reset; a reset neither
 * allocates nor frees (the library's state stays in the wrapper's block,
 * so a stream start moves no memory), also after level changes and many
 * resets in a row; an open whose allocation fails returns NULL without a
 * leak.
 *
 * The allocator is intercepted with the linker's --wrap option (calloc,
 * malloc, free), which counts live blocks and can fail the n-th request.
 */

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ldac_enc.h"
#include "ldac_testsig.h"

void *__real_calloc(size_t n, size_t size);
void *__real_malloc(size_t size);
void __real_free(void *p);

static long s_live;        /* blocks allocated and not freed */
static long s_requests;    /* allocation requests since the counter was cleared */
static long s_fail_at;     /* fail this request (1-based); 0: never */

static int fail_now(void)
{
    s_requests++;
    return s_fail_at != 0 && s_requests == s_fail_at;
}

void *__wrap_calloc(size_t n, size_t size)
{
    if (fail_now()) {
        return NULL;
    }
    void *p = __real_calloc(n, size);
    if (p != NULL) {
        s_live++;
    }
    return p;
}

void *__wrap_malloc(size_t size)
{
    if (fail_now()) {
        return NULL;
    }
    void *p = __real_malloc(size);
    if (p != NULL) {
        s_live++;
    }
    return p;
}

void __wrap_free(void *p)
{
    if (p != NULL) {
        s_live--;
    }
    __real_free(p);
}

static int s_failures;

/*
 * Block mode: the encoder under test (A, and the one of the no-memory
 * test) opens in one caller-owned block (ldac_enc_open_block()) large
 * enough for every rate and channel mode; the encoder it is compared with
 * (B) opens from the heap.
 */
static void *s_block;
static size_t s_block_bytes;

static ldac_enc_t *open_test(uint32_t rate, ldac_enc_chmode_t ch, ldac_enc_level_t level)
{
    return s_block != NULL ? ldac_enc_open_block(rate, ch, level, s_block, s_block_bytes)
                           : ldac_enc_open(rate, ch, level);
}

#define CHECK(cond, ...)                                     \
    do {                                                     \
        if (!(cond)) {                                       \
            fprintf(stderr, "%s:%d: ", __FILE__, __LINE__);  \
            fprintf(stderr, __VA_ARGS__);                    \
            fprintf(stderr, "\n");                           \
            s_failures++;                                    \
            return;                                          \
        }                                                    \
    } while (0)

/* Encode `frames` LDAC frames of g into e; returns false on an encoder error. */
static int feed(ldac_enc_t *e, ldac_testsig_t *g, int bits, unsigned frames, uint8_t *out_all)
{
    int16_t p16[LDAC_ENC_FRAME_SAMPLES_MAX * 2];
    int32_t p24[LDAC_ENC_FRAME_SAMPLES_MAX * 2];
    uint8_t out[LDAC_ENC_FRAME_MAX];
    const unsigned fs = ldac_enc_frame_samples(ldac_enc_rate(e));
    for (unsigned f = 0; f < frames; f++) {
        int n;
        if (bits == 24) {
            ldac_testsig_fill24(g, p24, fs);
            n = ldac_enc_encode_s24(e, p24, out, sizeof(out));
        } else {
            ldac_testsig_fill16(g, p16, fs);
            n = ldac_enc_encode_s16(e, p16, out, sizeof(out));
        }
        if (n != (int)ldac_enc_level_frame_octets(ldac_enc_level(e))) {
            return 0;
        }
        if (out_all != NULL) {
            memcpy(out_all + (size_t)f * LDAC_ENC_FRAME_MAX, out, (size_t)n);
        }
    }
    return 1;
}

/*
 * Encoder A: open at `open_level`, encode, change to `reset_level` (maybe
 * the same), encode, reset. Encoder B: newly opened at `reset_level`. Both
 * then get the same 600 frames; every frame must be equal.
 */
static void reset_equals_open(uint32_t rate, int bits, ldac_enc_level_t open_level, ldac_enc_level_t reset_level)
{
    enum { N = 600 };
    static uint8_t a_out[N * LDAC_ENC_FRAME_MAX], b_out[N * LDAC_ENC_FRAME_MAX];
    ldac_testsig_t g;

    ldac_testsig_init(&g, rate);
    ldac_enc_t *a = open_test(rate, LDAC_ENC_STEREO, open_level);
    CHECK(a != NULL, "open");
    CHECK(feed(a, &g, bits, 400, NULL), "encode before the level change");
    CHECK(ldac_enc_set_level(a, reset_level), "set_level");
    CHECK(feed(a, &g, bits, 250, NULL), "encode after the level change");
    CHECK(ldac_enc_reset(a), "reset");
    CHECK(ldac_enc_level(a) == reset_level, "reset keeps the level");

    ldac_enc_t *b = ldac_enc_open(rate, LDAC_ENC_STEREO, reset_level);
    CHECK(b != NULL, "open b");

    ldac_testsig_t ga = g, gb = g;   /* the same continuation for both */
    memset(a_out, 0, sizeof(a_out));
    memset(b_out, 0, sizeof(b_out));
    CHECK(feed(a, &ga, bits, N, a_out), "encode a after reset");
    CHECK(feed(b, &gb, bits, N, b_out), "encode b");
    CHECK(memcmp(a_out, b_out, sizeof(a_out)) == 0, "rate %u, %d-bit, open level %d, reset level %d: output differs",
          (unsigned)rate, bits, open_level, reset_level);
    ldac_enc_close(a);
    ldac_enc_close(b);
}

/*
 * Resets in a row, with level changes between them: no allocation request,
 * no block freed or taken, and the output after the last one still equals
 * a newly opened encoder's.
 */
static void reset_takes_no_memory(uint32_t rate)
{
    ldac_testsig_t g;
    ldac_testsig_init(&g, rate);
    ldac_enc_t *e = open_test(rate, LDAC_ENC_STEREO, LDAC_ENC_LEVEL_SQ);
    CHECK(e != NULL, "open");
    for (int i = 0; i < 20; i++) {
        CHECK(feed(e, &g, 24, 30, NULL), "encode %d", i);
        CHECK(ldac_enc_set_level(e, (ldac_enc_level_t)(i % LDAC_ENC_LEVELS)), "set_level %d", i);
        CHECK(feed(e, &g, 24, 5, NULL), "encode after level %d", i);
        long live0 = s_live;
        s_requests = 0;
        CHECK(ldac_enc_reset(e), "reset %d", i);
        CHECK(s_requests == 0, "rate %u: reset %d made %ld allocation requests", (unsigned)rate, i, s_requests);
        CHECK(s_live == live0, "rate %u: reset %d changed the live blocks by %ld", (unsigned)rate, i, s_live - live0);
    }
    ldac_enc_close(e);
}

/* A reset whose k-th allocation fails. Returns the number of requests a successful reset makes. */
static long failing_reset(long k)
{
    ldac_testsig_t g;
    ldac_testsig_init(&g, 48000);
    long live0 = s_live;
    ldac_enc_t *e = ldac_enc_open(48000, LDAC_ENC_STEREO, LDAC_ENC_LEVEL_SQ);
    if (e == NULL || !feed(e, &g, 24, 50, NULL)) {
        fprintf(stderr, "open/encode before the failing reset\n");
        s_failures++;
        return 0;
    }
    s_requests = 0;
    s_fail_at = k;
    int ok = ldac_enc_reset(e);
    s_fail_at = 0;
    long requests = s_requests;
    if (k == 0 || k > requests) {
        if (!ok || !feed(e, &g, 24, 10, NULL)) {
            fprintf(stderr, "reset without a failure: %d\n", ok);
            s_failures++;
        }
    } else {
        int16_t pcm[LDAC_ENC_FRAME_SAMPLES * 2] = { 0 };
        uint8_t out[LDAC_ENC_FRAME_MAX];
        if (ok) {
            fprintf(stderr, "reset with allocation %ld failing returned true\n", k);
            s_failures++;
        }
        if (ldac_enc_encode_s16(e, pcm, out, sizeof(out)) != -1 || ldac_enc_set_level(e, LDAC_ENC_LEVEL_HQ)) {
            fprintf(stderr, "encoder after a failed reset is still used\n");
            s_failures++;
        }
    }
    ldac_enc_close(e);
    if (s_live != live0) {
        fprintf(stderr, "allocation %ld failing: %ld blocks leaked\n", k, s_live - live0);
        s_failures++;
    }
    return requests;
}

/*
 * The block: same output as the heap (reset_equals_open with A in the
 * block and B from the heap), resets without memory traffic, an open and
 * close that take and free nothing from the heap, and the table copies in
 * the block where the build has them.
 */
static void block_cases(const uint32_t *rates, unsigned n_rates)
{
    const size_t st = ldac_enc_block_bytes(96000, LDAC_ENC_STEREO);
    const size_t dual = ldac_enc_block_bytes(96000, LDAC_ENC_DUAL_CHANNEL);
    s_block_bytes = ((st > dual ? st : dual) + 7u) & ~(size_t)7u;
    s_block = aligned_alloc(8, s_block_bytes);
    if (s_block == NULL) {
        fprintf(stderr, "block allocation\n");
        s_failures++;
        return;
    }
    for (unsigned r = 0; r < n_rates; r++) {
        for (int bits = 16; bits <= 24; bits += 8) {
            for (int lo = 0; lo < LDAC_ENC_LEVELS; lo++) {
                reset_equals_open(rates[r], bits, (ldac_enc_level_t)lo, (ldac_enc_level_t)lo);
                reset_equals_open(rates[r], bits, (ldac_enc_level_t)lo, (ldac_enc_level_t)((lo + 2) % LDAC_ENC_LEVELS));
            }
        }
        reset_takes_no_memory(rates[r]);
        /* Open, encode and close: nothing from the heap. */
        for (int ch = 0; ch < 2; ch++) {
            long live0 = s_live;
            s_requests = 0;
            ldac_enc_t *e = open_test(rates[r], ch ? LDAC_ENC_DUAL_CHANNEL : LDAC_ENC_STEREO, LDAC_ENC_LEVEL_HQ);
            long opened_with = s_requests;
            ldac_testsig_t g;
            ldac_testsig_init(&g, rates[r]);
            if (e == NULL || !feed(e, &g, 24, 20, NULL)) {
                fprintf(stderr, "block open/encode at %u, mode %d\n", (unsigned)rates[r], ch);
                s_failures++;
            }
            if (ldac_enc_tables_held() != 0) {
                fprintf(stderr, "block encoder's table copies counted as heap\n");
                s_failures++;
            }
            ldac_enc_close(e);
            if (opened_with != 0 || s_live != live0) {
                fprintf(stderr, "block open at %u: %ld allocation requests, %ld blocks left\n", (unsigned)rates[r],
                        opened_with, s_live - live0);
                s_failures++;
            }
        }
    }
    const size_t need = ldac_enc_block_bytes(48000, LDAC_ENC_STEREO);
    if (ldac_enc_open_block(48000, LDAC_ENC_STEREO, LDAC_ENC_LEVEL_SQ, s_block, need - 1) != NULL ||
        ldac_enc_open_block(48000, LDAC_ENC_STEREO, LDAC_ENC_LEVEL_SQ, (char *)s_block + 4, need) != NULL) {
        fprintf(stderr, "short or misaligned block accepted\n");
        s_failures++;
    }
    free(s_block);
    s_block = NULL;
    printf("block: %zu octets; output equal to the heap encoder's, resets and open take nothing from the heap\n",
           s_block_bytes);
}

int main(int argc, char *argv[])
{
    static const uint32_t rates[] = { 44100, 48000, 88200, 96000 };
    static const int bits[] = { 16, 24 };

    if (argc > 1 && strcmp(argv[1], "block") == 0) {
        block_cases(rates, sizeof(rates) / sizeof(rates[0]));
        if (s_failures) {
            fprintf(stderr, "%d failure(s)\n", s_failures);
            return 1;
        }
        return 0;
    }

    for (unsigned r = 0; r < sizeof(rates) / sizeof(rates[0]); r++) {
        for (unsigned b = 0; b < 2; b++) {
            for (int lo = 0; lo < LDAC_ENC_LEVELS; lo++) {
                reset_equals_open(rates[r], bits[b], (ldac_enc_level_t)lo, (ldac_enc_level_t)lo);
                reset_equals_open(rates[r], bits[b], (ldac_enc_level_t)lo,
                                  (ldac_enc_level_t)((lo + 2) % LDAC_ENC_LEVELS));
            }
        }
    }

    for (unsigned r = 0; r < sizeof(rates) / sizeof(rates[0]); r++) {
        reset_takes_no_memory(rates[r]);
    }
    long n = failing_reset(0);
    if (n != 0) {
        fprintf(stderr, "a reset made %ld allocation requests\n", n);
        s_failures++;
    }
    for (long k = 1; k <= n + 1; k++) {
        failing_reset(k);
    }
    /*
     * Opening fails cleanly at every allocation as well, except the table
     * copies of a build with LDAC_PORT: without them the encoder
     * opens and reads the flash tables.
     */
    ldac_enc_t *probe = ldac_enc_open(44100, LDAC_ENC_DUAL_CHANNEL, LDAC_ENC_LEVEL_MQ);
    const bool hot_build = ldac_enc_tables_internal(probe);
    ldac_enc_close(probe);
    for (long k = 1; k <= 10; k++) {
        long live0 = s_live;
        s_requests = 0;
        s_fail_at = k;
        ldac_enc_t *e = ldac_enc_open(44100, LDAC_ENC_DUAL_CHANNEL, LDAC_ENC_LEVEL_MQ);
        s_fail_at = 0;
        if (e != NULL && k <= s_requests && (!hot_build || ldac_enc_tables_internal(e))) {
            fprintf(stderr, "open with allocation %ld failing succeeded\n", k);
            s_failures++;
        }
        ldac_enc_close(e);
        if (s_live != live0) {
            fprintf(stderr, "open with allocation %ld failing: %ld blocks leaked\n", k, s_live - live0);
            s_failures++;
        }
    }

    if (s_failures) {
        fprintf(stderr, "%d failure(s)\n", s_failures);
        return 1;
    }
    printf("reset equals open and takes no memory; failing opens leak nothing\n");
    return 0;
}
