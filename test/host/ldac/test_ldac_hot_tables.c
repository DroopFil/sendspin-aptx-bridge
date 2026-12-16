/*
 * ldac.hot_tables: the per-frame tables copied into internal RAM while an
 * encoder is open (the port, components/ldac/port/ldac_hot_tables.h).
 *
 * - At every rate the encoder reads copies, and its output equals that of
 *   an encoder whose copies could not be allocated (flash tables).
 * - One encoder holds the copies at a time: of two encoders at different
 *   frame lengths open at the same time, the first holds them and the
 *   second reads flash; closed in either order, each produces what a lone
 *   encoder produces, and after the last close no block is left.
 * - When the holder's copies lie in its own block and the holder closes,
 *   an encoder still open reads nothing of that block any more.
 * - A reset keeps the copies in use.
 *
 * The bit-identity with the stock encoder is shown by the reference
 * comparisons, which run through the same copies.
 *
 * The allocator is intercepted with --wrap: malloc requests of 1 KB and
 * more (only the table copies are that large; the library's handle is
 * smaller and its state comes from calloc) fail while s_fail_tables is set.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ldac_enc.h"
#include "ldac_testsig.h"

void *__real_calloc(size_t n, size_t size);
void *__real_malloc(size_t size);
void __real_free(void *p);

static long s_live;
static int s_fail_tables;

void *__wrap_calloc(size_t n, size_t size)
{
    void *p = __real_calloc(n, size);
    if (p != NULL) {
        s_live++;
    }
    return p;
}

void *__wrap_malloc(size_t size)
{
    if (s_fail_tables && size >= 1024) {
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

enum { N = 300 };

/* Encode N frames of a fresh test signal; false on an encoder error. */
static int run(ldac_enc_t *e, uint8_t *out_all)
{
    int32_t p24[LDAC_ENC_FRAME_SAMPLES_MAX * 2];
    uint8_t out[LDAC_ENC_FRAME_MAX];
    ldac_testsig_t g;
    const unsigned fs = ldac_enc_frame_samples(ldac_enc_rate(e));

    ldac_testsig_init(&g, ldac_enc_rate(e));
    memset(out_all, 0, (size_t)N * LDAC_ENC_FRAME_MAX);
    for (unsigned f = 0; f < N; f++) {
        ldac_testsig_fill24(&g, p24, fs);
        const int n = ldac_enc_encode_s24(e, p24, out, sizeof(out));
        if (n != (int)ldac_enc_level_frame_octets(ldac_enc_level(e))) {
            return 0;
        }
        memcpy(out_all + (size_t)f * LDAC_ENC_FRAME_MAX, out, (size_t)n);
    }
    return 1;
}

static uint8_t s_a[N * LDAC_ENC_FRAME_MAX], s_b[N * LDAC_ENC_FRAME_MAX];

/* Lone encoder with copies against lone encoder without. */
static void copies_equal_flash(uint32_t rate)
{
    const long live0 = s_live;

    ldac_enc_t *e = ldac_enc_open(rate, LDAC_ENC_STEREO, LDAC_ENC_LEVEL_HQ);
    CHECK(e != NULL, "open %u", (unsigned)rate);
    CHECK(ldac_enc_tables_internal(e), "rate %u: tables not copied", (unsigned)rate);
    CHECK(run(e, s_a), "encode with copies");
    CHECK(ldac_enc_reset(e), "reset");
    CHECK(ldac_enc_tables_internal(e), "rate %u: copies lost by the reset", (unsigned)rate);
    ldac_enc_close(e);

    s_fail_tables = 1;
    e = ldac_enc_open(rate, LDAC_ENC_STEREO, LDAC_ENC_LEVEL_HQ);
    s_fail_tables = 0;
    CHECK(e != NULL, "open %u without copies", (unsigned)rate);
    CHECK(!ldac_enc_tables_internal(e), "rate %u: copies despite the failed allocation", (unsigned)rate);
    CHECK(run(e, s_b), "encode from flash");
    ldac_enc_close(e);

    CHECK(memcmp(s_a, s_b, sizeof(s_a)) == 0, "rate %u: output with copies differs from flash", (unsigned)rate);
    CHECK(s_live == live0, "rate %u: %ld blocks left", (unsigned)rate, s_live - live0);
}

/* Two encoders (48 and 96 kHz) open together; close order first_close_48 or not. */
static void two_encoders(int first_close_48)
{
    static uint8_t lone48[N * LDAC_ENC_FRAME_MAX], lone96[N * LDAC_ENC_FRAME_MAX];
    const long live0 = s_live;

    ldac_enc_t *e = ldac_enc_open(48000, LDAC_ENC_STEREO, LDAC_ENC_LEVEL_SQ);
    CHECK(e != NULL && run(e, lone48), "lone 48");
    ldac_enc_close(e);
    e = ldac_enc_open(96000, LDAC_ENC_STEREO, LDAC_ENC_LEVEL_SQ);
    CHECK(e != NULL && run(e, lone96), "lone 96");
    ldac_enc_close(e);

    ldac_enc_t *a = ldac_enc_open(48000, LDAC_ENC_STEREO, LDAC_ENC_LEVEL_SQ);
    ldac_enc_t *b = ldac_enc_open(96000, LDAC_ENC_STEREO, LDAC_ENC_LEVEL_SQ);
    CHECK(a != NULL && b != NULL, "open both");
    CHECK(ldac_enc_tables_internal(a) && !ldac_enc_tables_internal(b), "the first open holds the copies");
    CHECK(run(a, s_a) && memcmp(s_a, lone48, sizeof(s_a)) == 0, "48 kHz next to 96 kHz differs");
    CHECK(run(b, s_b) && memcmp(s_b, lone96, sizeof(s_b)) == 0, "96 kHz next to 48 kHz differs");

    ldac_enc_close(first_close_48 ? a : b);
    ldac_enc_t *rest = first_close_48 ? b : a;
    const uint8_t *lone = first_close_48 ? lone96 : lone48;
    /* From a fresh state (a reset equals an open, ldac.reset_equals_open). */
    CHECK(ldac_enc_reset(rest), "reset the remaining encoder");
    CHECK(run(rest, s_a) && memcmp(s_a, lone, sizeof(s_a)) == 0, "remaining encoder differs after the other closed");
    ldac_enc_close(rest);
    CHECK(s_live == live0, "%ld blocks left", s_live - live0);
}

/*
 * The holder's copies in its block: a second encoder of the same frame
 * length, opened meanwhile, keeps working after the holder closed and its
 * block was overwritten and freed.
 */
static void holder_block_freed(void)
{
    static uint8_t lone[N * LDAC_ENC_FRAME_MAX];
    const size_t bytes = ldac_enc_block_bytes(48000, LDAC_ENC_STEREO);
    void *blk = malloc(bytes);   /* at least 8-octet aligned on the host */
    CHECK(blk != NULL, "block");

    ldac_enc_t *e = ldac_enc_open(48000, LDAC_ENC_STEREO, LDAC_ENC_LEVEL_SQ);
    CHECK(e != NULL && run(e, lone), "lone 48");
    ldac_enc_close(e);

    ldac_enc_t *a = ldac_enc_open_block(48000, LDAC_ENC_STEREO, LDAC_ENC_LEVEL_SQ, blk, bytes);
    ldac_enc_t *b = ldac_enc_open(48000, LDAC_ENC_STEREO, LDAC_ENC_LEVEL_SQ);
    CHECK(a != NULL && b != NULL, "open both");
    CHECK(ldac_enc_tables_internal(a) && !ldac_enc_tables_internal(b), "the block's encoder holds the copies");
    CHECK(ldac_enc_tables_held() == 0, "copies in a block take no heap: %zu", ldac_enc_tables_held());
    ldac_enc_close(a);
    memset(blk, 0xa5, bytes);
    free(blk);
    CHECK(ldac_enc_reset(b), "reset");
    CHECK(run(b, s_b) && memcmp(s_b, lone, sizeof(s_b)) == 0, "encoder differs after the holder's block was freed");
    ldac_enc_close(b);
}

/*
 * The accounting the Bluetooth stream's memory need is computed from:
 * what an encoder at a rate takes, what is held now, and that a switch
 * from 48 to 96 kHz (close, then open) needs the difference.
 */
static void accounting(void)
{
    const size_t b48 = ldac_enc_tables_bytes(48000), b96 = ldac_enc_tables_bytes(96000);
    CHECK(b48 != 0 && b96 > b48, "sizes 48k %zu 96k %zu", b48, b96);
    CHECK(ldac_enc_tables_bytes(44100) == b48 && ldac_enc_tables_bytes(88200) == b96, "same frame length, same size");
    CHECK(ldac_enc_tables_bytes(32000) == 0, "unsupported rate");
    CHECK(ldac_enc_tables_held() == 0, "held before any open: %zu", ldac_enc_tables_held());

    ldac_enc_t *a = ldac_enc_open(48000, LDAC_ENC_STEREO, LDAC_ENC_LEVEL_SQ);
    CHECK(a != NULL && ldac_enc_tables_held() == b48, "held at 48k %zu", ldac_enc_tables_held());
    ldac_enc_t *b = ldac_enc_open(96000, LDAC_ENC_STEREO, LDAC_ENC_LEVEL_SQ);
    /* The second encoder reads flash: nothing more is held. */
    CHECK(b != NULL && ldac_enc_tables_held() == b48, "held with both %zu", ldac_enc_tables_held());
    ldac_enc_close(a);
    CHECK(ldac_enc_tables_held() == 0, "held after the holder closed %zu", ldac_enc_tables_held());
    ldac_enc_close(b);
    b = ldac_enc_open(96000, LDAC_ENC_STEREO, LDAC_ENC_LEVEL_SQ);
    CHECK(b != NULL && ldac_enc_tables_held() == b96, "held at 96k %zu", ldac_enc_tables_held());
    ldac_enc_close(b);
    CHECK(ldac_enc_tables_held() == 0, "held after the last close %zu", ldac_enc_tables_held());

    s_fail_tables = 1;
    a = ldac_enc_open(96000, LDAC_ENC_STEREO, LDAC_ENC_LEVEL_SQ);
    s_fail_tables = 0;
    CHECK(a != NULL && !ldac_enc_tables_internal(a) && ldac_enc_tables_held() == 0, "no copies: nothing held");
    ldac_enc_close(a);
}

int main(void)
{
    accounting();
    static const uint32_t rates[] = { 44100, 48000, 88200, 96000 };

    for (unsigned i = 0; i < sizeof(rates) / sizeof(rates[0]); i++) {
        copies_equal_flash(rates[i]);
    }
    two_encoders(1);
    two_encoders(0);
    holder_block_freed();

    if (s_failures != 0) {
        fprintf(stderr, "%d failure(s)\n", s_failures);
        return 1;
    }
    printf("ldac hot tables: ok\n");
    return 0;
}
