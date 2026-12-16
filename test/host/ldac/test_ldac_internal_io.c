/*
 * ldac.internal_io: the wrapper built with LDAC_ENC_INTERNAL_IO (the
 * library compiled without the external RAM cache workaround on revision 1
 * chips) never hands the library an address outside internal RAM, and its
 * staged paths produce the same frames as the direct ones.
 *
 * ldac_enc_host_internal() plays the target's esp_ptr_internal(): the
 * caller's PCM and output buffers count as external while `s_external` is
 * set, a range set by the test (s_ext_lo .. s_ext_hi) always, everything
 * else as internal. ldaclib_encode() is intercepted with the linker's
 * --wrap option to check, over their whole extent, the addresses it
 * receives (input, output, handle) and the tables it reads through the
 * port's pointers; the library then writes into a buffer of its own with
 * guard octets after the frame, which must keep their value.
 *
 * The caller's output buffer has exactly the frame's size and is followed
 * by guard octets as well.
 *
 * Cases: 44.1/48/96 kHz, 16 and 24 bits, every level, a level change in
 * the stream; a context, or a block any part of which would lie in external
 * RAM, makes the open fail instead of being used.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ldac_enc.h"
#include "ldac_testsig.h"
#include "ldaclib.h"

size_t ldac_state_pool_handle_bytes(void);
void ldac_hot_tables_each(unsigned frame_samples, void (*fn)(const void *p, size_t bytes, void *arg), void *arg);

#define GUARD_OCTETS 32u
#define GUARD_VALUE 0xa5u

/* The caller's buffers: the ones that may be "external". */
static int32_t s_p24[LDAC_ENC_FRAME_SAMPLES_MAX * 2];
static int16_t s_p16[LDAC_ENC_FRAME_SAMPLES_MAX * 2];
static uint8_t s_out[LDAC_ENC_FRAME_MAX + GUARD_OCTETS];

static bool s_external;      /* the caller's buffers count as external */
static bool s_all_external;  /* every address counts as external (failed placement) */
static const char *s_ext_lo, *s_ext_hi;   /* a range that counts as external */
static int s_violations;     /* library calls that received an external address */
static int s_overruns;       /* library calls that wrote past the frame */
static unsigned s_lib_calls;

static bool in(const void *p, size_t bytes, const void *buf, size_t buf_bytes)
{
    const char *a = p, *b = buf;
    return a < b + buf_bytes && a + bytes > b;
}

bool ldac_enc_host_internal(const void *p, size_t bytes)
{
    if (s_all_external) {
        return false;
    }
    if (s_ext_lo != NULL && in(p, bytes, s_ext_lo, (size_t)(s_ext_hi - s_ext_lo))) {
        return false;
    }
    if (!s_external) {
        return true;
    }
    return !in(p, bytes, s_p24, sizeof(s_p24)) && !in(p, bytes, s_p16, sizeof(s_p16)) &&
           !in(p, bytes, s_out, sizeof(s_out));
}

static void check_table(const void *p, size_t bytes, void *arg)
{
    if (p == NULL || !ldac_enc_host_internal(p, bytes)) {
        (*(int *)arg)++;
    }
}

LDAC_RESULT __real_ldaclib_encode(HANDLE_LDAC h, char *ap_pcm[], LDAC_SMPL_FMT_T fmt, unsigned char *p_stream,
                                  int *p_nbytes_used);

LDAC_RESULT __wrap_ldaclib_encode(HANDLE_LDAC h, char *ap_pcm[], LDAC_SMPL_FMT_T fmt, unsigned char *p_stream,
                                  int *p_nbytes_used)
{
    static unsigned char lib_out[LDAC_ENC_FRAME_MAX + GUARD_OCTETS];
    int sfid, cci, frame_length, frame_status, fs;
    s_lib_calls++;
    ldaclib_get_config_info(h, &sfid, &cci, &frame_length, &frame_status);
    ldaclib_get_frame_samples(sfid, &fs);
    /* The whole extent of every address the library is given. */
    const size_t smp = fmt == LDAC_SMPL_FMT_S16 ? 2u : 4u;
    const size_t ch_bytes = ap_pcm[1] == NULL ? (size_t)fs * 2u * smp : (size_t)fs * smp;
    int bad = 0;
    for (int i = 0; i < 2; i++) {
        if (ap_pcm[i] != NULL && !ldac_enc_host_internal(ap_pcm[i], ch_bytes)) {
            bad++;
        }
    }
    if (!ldac_enc_host_internal(p_stream, (size_t)frame_length) ||
        !ldac_enc_host_internal(h, ldac_state_pool_handle_bytes())) {
        bad++;
    }
    ldac_hot_tables_each((unsigned)fs, check_table, &bad);
    if (bad != 0) {
        s_violations++;
    }
    /* The library writes into a frame followed by guard octets. */
    memset(lib_out, GUARD_VALUE, sizeof(lib_out));
    LDAC_RESULT r = __real_ldaclib_encode(h, ap_pcm, fmt, lib_out, p_nbytes_used);
    for (size_t i = (size_t)frame_length; i < sizeof(lib_out); i++) {
        if (lib_out[i] != GUARD_VALUE) {
            s_overruns++;
            break;
        }
    }
    memcpy(p_stream, lib_out, (size_t)frame_length);
    return r;
}

static int s_failures;

#define CHECK(cond, ...)                                     \
    do {                                                     \
        if (!(cond)) {                                       \
            fprintf(stderr, "%s:%d: ", __FILE__, __LINE__);  \
            fprintf(stderr, __VA_ARGS__);                    \
            fprintf(stderr, "\n");                           \
            s_failures++;                                    \
            return 0;                                        \
        }                                                    \
    } while (0)

/* CRC of `frames` frames of the test signal at this rate, width and level (changed half way). */
static uint32_t run(uint32_t rate, int bits, ldac_enc_level_t level, ldac_enc_level_t level2, bool external,
                    bool pulled, bool block)
{
    s_external = external;
    void *blk = NULL;
    ldac_enc_t *e;
    if (block) {
        /* Everything in one block, as the codec back end opens it. */
        const size_t bytes = ldac_enc_block_bytes(rate, LDAC_ENC_STEREO);
        blk = aligned_alloc(8, (bytes + 7u) & ~(size_t)7u);
        e = ldac_enc_open_block(rate, LDAC_ENC_STEREO, level, blk, bytes);
    } else {
        e = ldac_enc_open(rate, LDAC_ENC_STEREO, level);
    }
    CHECK(e != NULL, "open %u", (unsigned)rate);
    ldac_testsig_t g;
    ldac_testsig_init(&g, rate);
    const unsigned fs = ldac_enc_frame_samples(rate);
    uint32_t crc = 0;
    const unsigned frames = 120;
    for (unsigned f = 0; f < frames; f++) {
        if (f == frames / 2 && level2 != level) {
            CHECK(ldac_enc_set_level(e, level2), "set level");
        }
        const unsigned octets = ldac_enc_level_frame_octets(ldac_enc_level(e));
        memset(s_out, GUARD_VALUE, sizeof(s_out));
        int n;
        if (bits == 24 && pulled) {
            /* Frames written into the encoder's own input area and encoded there. */
            size_t bytes;
            int32_t *in = ldac_enc_staging_s24(e, &bytes);
            CHECK(in != NULL && bytes == (size_t)fs * 2u * sizeof(int32_t), "staging area");
            ldac_testsig_fill24(&g, in, fs);
            n = ldac_enc_encode_staged_s24(e, s_out, octets);
        } else if (bits == 24) {
            ldac_testsig_fill24(&g, s_p24, fs);
            n = ldac_enc_encode_s24(e, s_p24, s_out, octets);
        } else {
            ldac_testsig_fill16(&g, s_p16, fs);
            n = ldac_enc_encode_s16(e, s_p16, s_out, octets);
        }
        CHECK(n == (int)octets, "frame %u: %d octets", f, n);
        for (size_t i = octets; i < sizeof(s_out); i++) {
            CHECK(s_out[i] == GUARD_VALUE, "frame %u: octet +%zu past the frame written", f, i - octets);
        }
        crc = ldac_testsig_crc32(crc, s_out, (size_t)n);
    }
    ldac_enc_close(e);
    free(blk);
    s_external = false;
    return crc;
}

int main(void)
{
    static const uint32_t rates[] = { 44100, 48000, 96000 };
    unsigned cases = 0;
    for (size_t r = 0; r < sizeof(rates) / sizeof(rates[0]); r++) {
        for (int bits = 16; bits <= 24; bits += 8) {
            for (int l = 0; l < LDAC_ENC_LEVELS; l++) {
                ldac_enc_level_t lv = (ldac_enc_level_t)l, lv2 = (ldac_enc_level_t)((l + 2) % LDAC_ENC_LEVELS);
                s_violations = 0;
                uint32_t direct = run(rates[r], bits, lv, lv2, false, false, false);
                uint32_t staged = run(rates[r], bits, lv, lv2, true, false, false);
                uint32_t pulled = bits == 24 ? run(rates[r], bits, lv, lv2, true, true, false) : direct;
                uint32_t blocked = run(rates[r], bits, lv, lv2, true, bits == 24, true);
                if (blocked != direct) {
                    fprintf(stderr, "%u Hz %d bit level %d: direct %08x in one block %08x\n", (unsigned)rates[r], bits,
                            l, (unsigned)direct, (unsigned)blocked);
                    s_failures++;
                }
                if (pulled != direct) {
                    fprintf(stderr, "%u Hz %d bit level %d: direct %08x from the input area %08x\n",
                            (unsigned)rates[r], bits, l, (unsigned)direct, (unsigned)pulled);
                    s_failures++;
                }
                if (direct != staged || direct == 0) {
                    fprintf(stderr, "%u Hz %d bit level %d: direct %08x staged %08x\n", (unsigned)rates[r], bits, l,
                            (unsigned)direct, (unsigned)staged);
                    s_failures++;
                }
                if (s_overruns != 0) {
                    fprintf(stderr, "%u Hz %d bit level %d: %d library calls wrote past the frame\n",
                            (unsigned)rates[r], bits, l, s_overruns);
                    s_failures++;
                    s_overruns = 0;
                }
                if (s_violations != 0) {
                    fprintf(stderr, "%u Hz %d bit level %d: %d library calls with an external address\n",
                            (unsigned)rates[r], bits, l, s_violations);
                    s_failures++;
                }
                cases++;
            }
        }
    }
    if (s_lib_calls == 0) {
        fprintf(stderr, "the library was not called through the wrapper\n");
        s_failures++;
    }
    /* A context, handle or state outside internal RAM: the open fails, nothing is used. */
    s_all_external = true;
    ldac_enc_t *e = ldac_enc_open(48000, LDAC_ENC_STEREO, LDAC_ENC_LEVEL_HQ);
    s_all_external = false;
    if (e != NULL) {
        fprintf(stderr, "open succeeded with external memory\n");
        ldac_enc_close(e);
        s_failures++;
    }
    /* The same for a block outside internal RAM. */
    {
        const size_t bytes = ldac_enc_block_bytes(96000, LDAC_ENC_STEREO);
        void *blk = aligned_alloc(8, (bytes + 7u) & ~(size_t)7u);
        s_all_external = true;
        e = ldac_enc_open_block(96000, LDAC_ENC_STEREO, LDAC_ENC_LEVEL_HQ, blk, bytes);
        s_all_external = false;
        if (e != NULL) {
            fprintf(stderr, "open in an external block succeeded\n");
            ldac_enc_close(e);
            s_failures++;
        }
        /* A block whose tail (the table copies) lies in external RAM is refused. */
        s_ext_lo = (const char *)blk + bytes - 8;
        s_ext_hi = (const char *)blk + bytes;
        e = ldac_enc_open_block(96000, LDAC_ENC_STEREO, LDAC_ENC_LEVEL_HQ, blk, bytes);
        s_ext_lo = s_ext_hi = NULL;
        if (e != NULL) {
            fprintf(stderr, "open in a block with an external tail succeeded\n");
            ldac_enc_close(e);
            s_failures++;
        }
        /* A block one octet short is refused. */
        e = ldac_enc_open_block(96000, LDAC_ENC_STEREO, LDAC_ENC_LEVEL_HQ, blk, bytes - 1);
        if (e != NULL) {
            fprintf(stderr, "open in a short block succeeded\n");
            ldac_enc_close(e);
            s_failures++;
        }
        free(blk);
        printf("block: %zu B at 96 kHz, %zu B at 48 kHz, stereo\n", bytes, ldac_enc_block_bytes(48000, LDAC_ENC_STEREO));
    }
    printf("internal_io: %u cases, %u library calls, %d failures\n", cases, s_lib_calls, s_failures);
    return s_failures != 0;
}
