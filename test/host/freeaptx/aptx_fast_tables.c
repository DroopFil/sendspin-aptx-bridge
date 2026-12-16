/*
 * freeaptx.fast_tables: the fast encoder's table copies (aptx_init). With
 * the copies the encoder reports internal tables; when the copy cannot be
 * allocated it reads the flash tables. Both give the same bitstream, for
 * aptX and aptX HD, also across aptx_reset(). The bit-identity with the unmodified library is shown by the
 * stream comparisons, which run through the copies.
 *
 * The encoder source is included so its copy allocator can be replaced.
 */

#include <stdio.h>
#include <stdlib.h>

static int s_fail_tables;

static void *test_tables_alloc(size_t size)
{
    if (s_fail_tables) {
        return NULL;
    }
    return malloc(size);
}
#define tables_alloc(size) test_tables_alloc(size)

#include "aptx_enc_fast.c"

static int s_failures;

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

enum { FRAMES = 48000 };

static int32_t s_pcm[FRAMES * 2];
static uint8_t s_a[FRAMES / 4 * 6], s_b[FRAMES / 4 * 6];

/* Deterministic full-scale 24-bit test signal: two tones plus noise. */
static void make_signal(void)
{
    uint32_t x = 12345, ph0 = 0, ph1 = 0;
    for (size_t i = 0; i < FRAMES; i++) {
        x = x * 1664525u + 1013904223u;
        ph0 += 0x0123456u;
        ph1 += 0x00fedcbu;
        const int32_t tri0 = (int32_t)(ph0 >> 8) - (1 << 23);
        const int32_t tri1 = (int32_t)(ph1 >> 8) - (1 << 23);
        const int32_t noise = (int32_t)(x >> 12) - (1 << 19);
        s_pcm[2 * i] = tri0 / 2 + noise;
        s_pcm[2 * i + 1] = tri1 / 2 - noise;
    }
}

static size_t encode(struct aptx_context *ctx, uint8_t *out, size_t cap)
{
    /* Two halves with a reset in between: the reset keeps the tables. */
    size_t n = aptx_fast_encode24(ctx, s_pcm, FRAMES / 2, out, cap);
    aptx_reset(ctx);
    n += aptx_fast_encode24(ctx, s_pcm + FRAMES, FRAMES / 2, out + n, cap - n);
    return n;
}

static void copies_equal_flash(int hd)
{
    struct aptx_context *ctx = aptx_init(hd);
    CHECK(ctx != NULL, "init");
    CHECK(aptx_fast_tables_internal(ctx), "hd=%d: tables not copied", hd);
    const size_t na = encode(ctx, s_a, sizeof(s_a));
    aptx_finish(ctx);

    s_fail_tables = 1;
    ctx = aptx_init(hd);
    s_fail_tables = 0;
    CHECK(ctx != NULL, "init without copies");
    CHECK(!aptx_fast_tables_internal(ctx), "hd=%d: copies despite the failed allocation", hd);
    const size_t nb = encode(ctx, s_b, sizeof(s_b));
    aptx_finish(ctx);

    CHECK(na == nb && na == (size_t)(FRAMES / 4) * (hd ? 6 : 4), "hd=%d: lengths %zu %zu", hd, na, nb);
    CHECK(memcmp(s_a, s_b, na) == 0, "hd=%d: output with copies differs from flash", hd);
}

int main(void)
{
    make_signal();
    copies_equal_flash(0);
    copies_equal_flash(1);
    if (s_failures != 0) {
        fprintf(stderr, "%d failure(s)\n", s_failures);
        return 1;
    }
    printf("aptX fast tables: ok\n");
    return 0;
}
