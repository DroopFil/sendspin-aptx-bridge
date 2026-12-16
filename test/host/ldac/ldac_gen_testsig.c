/*
 * Write the integer test signal of ldac_testsig.h as s16le and as packed
 * s24le (the full 24-bit values).
 *
 *   ldac_gen_testsig <rate> <seconds> <out.s16le> <out.s24le>
 */

#include <stdio.h>
#include <stdlib.h>

#include "ldac_testsig.h"

int main(int argc, char *argv[])
{
    if (argc != 5) {
        fprintf(stderr, "usage: %s <rate> <seconds> <out.s16le> <out.s24le>\n", argv[0]);
        return 2;
    }
    uint32_t rate = (uint32_t)atol(argv[1]);
    uint32_t frames = rate * (uint32_t)atol(argv[2]);
    FILE *f16 = fopen(argv[3], "wb"), *f24 = fopen(argv[4], "wb");
    if (rate == 0 || frames == 0 || f16 == NULL || f24 == NULL) {
        perror("ldac_gen_testsig");
        return 1;
    }
    ldac_testsig_t g;
    ldac_testsig_init(&g, rate);
    for (uint32_t i = 0; i < frames; i++) {
        int32_t s[2];
        ldac_testsig_next(&g, &s[0], &s[1]);
        for (int c = 0; c < 2; c++) {
            uint32_t u = (uint32_t)s[c];
            uint16_t v16 = (uint16_t)(s[c] >> 8);
            unsigned char b16[2] = { (unsigned char)v16, (unsigned char)(v16 >> 8) };
            unsigned char b24[3] = { (unsigned char)u, (unsigned char)(u >> 8), (unsigned char)(u >> 16) };
            if (fwrite(b16, 1, 2, f16) != 2 || fwrite(b24, 1, 3, f24) != 3) {
                perror("fwrite");
                return 1;
            }
        }
    }
    if (fclose(f16) != 0 || fclose(f24) != 0) {
        perror("fclose");
        return 1;
    }
    printf("%u stereo frames at %u Hz\n", (unsigned)frames, (unsigned)rate);
    return 0;
}
