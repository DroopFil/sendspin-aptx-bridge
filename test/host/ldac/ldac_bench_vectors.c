/*
 * ldac.bench_vectors: CRC-32 of the encoded output of each benchmark case
 * (LDAC_BENCH_CASES, LDAC_BENCH_MATRIX_CASES and LDAC_BENCH_HIRES_CASES in
 * ldac_testsig.h) from the host build of the wrapper,
 * for comparison with the crc= field the on-device benchmark prints for the
 * same build variant (float or fixed point). Prints one line per case:
 *
 *   VECTOR case=<name> arith=<float|fixed> frames=<n> crc=<hex>
 */

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "ldac_enc.h"
#include "ldac_testsig.h"

#ifndef LDAC_ARITH_NAME
#define LDAC_ARITH_NAME "float"
#endif

#define CASE_ENTRY(n, r, l, b) { n, r, l, b },
static const ldac_bench_case_t s_cases[] = { LDAC_BENCH_CASES(CASE_ENTRY) LDAC_BENCH_MATRIX_CASES(CASE_ENTRY)
                                                 LDAC_BENCH_HIRES_CASES(CASE_ENTRY) };

int main(int argc, char *argv[])
{
    const char *only = argc > 1 ? argv[1] : NULL;
    int rc = 0;

    for (size_t c = 0; c < sizeof(s_cases) / sizeof(s_cases[0]); c++) {
        const ldac_bench_case_t *k = &s_cases[c];
        if (only != NULL && strcmp(only, k->name) != 0) {
            continue;
        }
        ldac_enc_t *e = ldac_enc_open(k->rate, LDAC_ENC_STEREO, (ldac_enc_level_t)k->level);
        if (e == NULL) {
            fprintf(stderr, "%s: open failed\n", k->name);
            return 1;
        }
        ldac_testsig_t g;
        ldac_testsig_init(&g, k->rate);
        uint32_t crc = 0;
        int16_t p16[LDAC_ENC_FRAME_SAMPLES_MAX * 2];
        int32_t p24[LDAC_ENC_FRAME_SAMPLES_MAX * 2];
        const unsigned fs = ldac_enc_frame_samples(k->rate);
        uint8_t out[LDAC_ENC_FRAME_MAX];
        for (uint32_t f = 0; f < LDAC_BENCH_CRC_FRAMES; f++) {
            int n;
            if (k->bits == 24) {
                ldac_testsig_fill24(&g, p24, fs);
                n = ldac_enc_encode_s24(e, p24, out, sizeof(out));
            } else {
                ldac_testsig_fill16(&g, p16, fs);
                n = ldac_enc_encode_s16(e, p16, out, sizeof(out));
            }
            if (n <= 0) {
                fprintf(stderr, "%s: encode failed at frame %u\n", k->name, (unsigned)f);
                rc = 1;
                break;
            }
            crc = ldac_testsig_crc32(crc, out, (size_t)n);
        }
        ldac_enc_close(e);
        printf("VECTOR case=%s arith=%s frames=%u crc=%08" PRIx32 "\n", k->name, LDAC_ARITH_NAME,
               (unsigned)LDAC_BENCH_CRC_FRAMES, crc);
    }
    return rc;
}
