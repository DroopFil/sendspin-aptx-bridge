/*
 * faac.bench_vectors: the CRC-32 of the first AAC_BENCH_CRC_FRAMES access
 * units of each benchmark case (faac_bench_cases.h) on the host, for the
 * device's RESULT lines (crc=) to be compared with. Also checks that the
 * per-frame ceiling holds on this signal.
 */

#include <stdio.h>
#include <stdlib.h>

#include "aac_enc.h"
#include "faac_bench_cases.h"
#include "ldac_testsig.h"

int main(void)
{
    static int32_t pcm24[AAC_ENC_FRAME_SAMPLES * 2];
    static int16_t pcm16[AAC_ENC_FRAME_SAMPLES * 2];
    static uint8_t au[AAC_ENC_AU_MAX];
    int fail = 0;
#define RUN(name_, rate_, bits_, br_, peak_, rc_)                                                           \
    {                                                                                                       \
        aac_enc_cfg_t cfg = { .rate_hz = rate_, .bits = bits_, .bitrate_bps = br_, .peak_bps = peak_,       \
                              .rc = rc_ ? AAC_ENC_RC_CBR : AAC_ENC_RC_ABR, .flags = AAC_ENC_F_DEFAULT };     \
        aac_enc_t *e;                                                                                       \
        if (aac_enc_open(&cfg, &e) != ESP_OK) {                                                             \
            printf("%s: open failed\n", #name_);                                                            \
            return 1;                                                                                       \
        }                                                                                                   \
        ldac_testsig_t g;                                                                                   \
        ldac_testsig_init(&g, rate_);                                                                       \
        uint32_t crc = 0, max = 0, limit = (uint32_t)((uint64_t)peak_ * 1024u / rate_ / 8u) + 1u;           \
        uint64_t bytes = 0;                                                                                 \
        for (unsigned f = 0; f < AAC_BENCH_CRC_FRAMES; f++) {                                               \
            int n;                                                                                          \
            if (bits_ == 24) {                                                                              \
                ldac_testsig_fill24(&g, pcm24, AAC_ENC_FRAME_SAMPLES);                                      \
                n = aac_enc_encode_s24(e, pcm24, au, sizeof(au));                                           \
            } else {                                                                                        \
                ldac_testsig_fill16(&g, pcm16, AAC_ENC_FRAME_SAMPLES);                                      \
                n = aac_enc_encode_s16(e, pcm16, au, sizeof(au));                                           \
            }                                                                                               \
            if (n <= 0) {                                                                                   \
                printf("%s: encode failed\n", #name_);                                                      \
                return 1;                                                                                   \
            }                                                                                               \
            crc = ldac_testsig_crc32(crc, au, (size_t)n);                                                   \
            bytes += (uint64_t)n;                                                                           \
            if ((uint32_t)n > max) max = (uint32_t)n;                                                       \
        }                                                                                                   \
        if (max > limit) {                                                                                  \
            printf("FAIL %s: unit of %u octets above %u\n", #name_, max, limit);                            \
            fail = 1;                                                                                       \
        }                                                                                                   \
        printf("%-16s crc=%08x max_au=%u mean_kbps=%.1f\n", #name_, crc, max,                               \
               (double)bytes * 8.0 * rate_ / (AAC_BENCH_CRC_FRAMES * 1024.0) / 1000.0);                     \
        aac_enc_close(e);                                                                                   \
    }
    AAC_BENCH_CASES(RUN)
    return fail;
}
