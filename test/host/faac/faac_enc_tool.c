/*
 * Encodes an s32le file (interleaved stereo, 24-bit values in int32) into a
 * file of raw access units, each preceded by its length (two octets,
 * little-endian).
 *
 *   faac_enc <in.s32le> <out.au> --rate R --br B [--peak P] [--rc abr|cbr]
 *            [--bits 24|16|16r] [--flags tns,ms,is,noshort|none]
 *
 * Built against FAAC's public API (FAAC_TOOL_API: the stock library and the
 * patched levels) or against the project's wrapper (FAAC_TOOL_WRAP). Both
 * feed two frames of silence first, as the wrapper primes the encoder, so
 * the two give the same access units for the same input. --bits 16 passes
 * the samples to the 16-bit input (they must have zero low eight bits);
 * 16r rounds them to 16 bits first. With FAAC_STATS (the statistics build of
 * the stock library) the frames the per-frame ceiling made the encoder code
 * again are counted. The summary line goes to stdout.
 */

#include <stdint.h>
#include <stdio.h>
#include <time.h>
#include <stdlib.h>
#include <string.h>

#ifdef FAAC_TOOL_WRAP
#include "aac_enc.h"
#else
#include "faac.h"
#endif

#ifdef FAAC_STATS
#include "frame.h"
extern faacEncStats g_faacStats;
#endif

#define FS 1024u

static int read_all(const char *path, int32_t **pcm, size_t *frames)
{
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        perror(path);
        return -1;
    }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    *frames = (size_t)n / 8u;
    *pcm = malloc((size_t)n + 1);
    if (*pcm == NULL || fread(*pcm, 1, (size_t)n, f) != (size_t)n) {
        fclose(f);
        return -1;
    }
    fclose(f);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, "usage: %s <in.s32le> <out.au> --rate R --br B [options]\n", argv[0]);
        return 2;
    }
    uint32_t rate = 48000, br = 0, peak = 0;
    int cbr = 0, bits = 24, round16 = 0;
    int tns = 1, ms = 1, is = 1, noshort = 0;
    for (int i = 3; i < argc; i++) {
        const char *a = argv[i];
        const char *v = i + 1 < argc ? argv[i + 1] : "";
        if (strcmp(a, "--rate") == 0) { rate = (uint32_t)atol(v); i++; }
        else if (strcmp(a, "--br") == 0) { br = (uint32_t)atol(v); i++; }
        else if (strcmp(a, "--peak") == 0) { peak = (uint32_t)atol(v); i++; }
        else if (strcmp(a, "--rc") == 0) { cbr = strcmp(v, "cbr") == 0; i++; }
        else if (strcmp(a, "--bits") == 0) { bits = atoi(v); round16 = strcmp(v, "16r") == 0; i++; }
        else if (strcmp(a, "--flags") == 0) {
            tns = strstr(v, "tns") != NULL;
            ms = strstr(v, "ms") != NULL;
            is = strstr(v, "is") != NULL;
            noshort = strstr(v, "noshort") != NULL;
            i++;
        } else {
            fprintf(stderr, "unknown option %s\n", a);
            return 2;
        }
    }
    int32_t *pcm;
    size_t frames;
    if (read_all(argv[1], &pcm, &frames) != 0) {
        return 1;
    }
    frames -= frames % FS;
    int16_t *pcm16 = NULL;
    if (bits == 16) {
        pcm16 = malloc(frames * 2 * sizeof(*pcm16));
        for (size_t i = 0; i < frames * 2; i++) {
            int32_t s = pcm[i];
            if (round16) {
                s = (s + 128) >> 8;
                if (s > 32767) s = 32767;
            } else {
                if ((s & 0xFF) != 0) {
                    fprintf(stderr, "sample %zu has low bits set; use --bits 16r\n", i);
                    return 1;
                }
                s >>= 8;
            }
            pcm16[i] = (int16_t)s;
        }
    }

    FILE *out = fopen(argv[2], "wb");
    if (out == NULL) {
        perror(argv[2]);
        return 1;
    }
    static uint8_t au[8192];
    static int32_t silence[FS * 2];

#ifdef FAAC_TOOL_WRAP
    aac_enc_cfg_t cfg = {
        .rate_hz = rate, .bits = (unsigned)bits, .bitrate_bps = br, .peak_bps = peak,
        .rc = cbr ? AAC_ENC_RC_CBR : AAC_ENC_RC_ABR,
        .flags = (tns ? AAC_ENC_F_TNS : 0) | (ms ? AAC_ENC_F_MS : 0) | (is ? AAC_ENC_F_IS : 0) |
                 (noshort ? AAC_ENC_F_NOSHORT : 0),
        .place = 0,
    };
    aac_enc_t *e;
    if (aac_enc_open(&cfg, &e) != ESP_OK) {
        fprintf(stderr, "aac_enc_open failed\n");
        return 1;
    }
    (void)silence;
#else
    faac_params p;
    faac_params_init(&p, sizeof(p));
    p.sample_rate = rate;
    p.channels = 2;
    p.object_type = FAAC_OBJ_LC;
    p.stream_format = FAAC_STREAM_RAW;
    p.input_format = bits == 16 ? FAAC_INPUT_16BIT : FAAC_INPUT_24IN32;
    p.bit_rate = br;
    p.peak_bit_rate = peak;
    p.rate_control = cbr ? FAAC_RC_CBR : FAAC_RC_ABR;
    p.flags = tns ? FAAC_FLAG_TNS : 0;
    p.stereo_mode = ms && is ? FAAC_STEREO_AUTO : ms ? FAAC_STEREO_MS : is ? FAAC_STEREO_IS : FAAC_STEREO_LR;
    p.short_control = noshort ? FAAC_SHORTCTL_NOSHORT : FAAC_SHORTCTL_NORMAL;
    faac_encoder *h = NULL;
    faac_status st = faac_encoder_open(&p, &h);
    if (st != FAAC_OK) {
        fprintf(stderr, "faac_encoder_open: %s\n", faac_strerror(st));
        return 1;
    }
    for (int k = 0; k < 2; k++) {
        uint32_t w = 0;
        st = faac_encoder_encode(h, silence, FS * 2, au, sizeof(au), &w);
        if (st != FAAC_OK || w != 0) {
            fprintf(stderr, "priming: unexpected output\n");
            return 1;
        }
    }
#endif

    size_t n_au = 0, total = 0, max_au = 0;
    /* FAAC_TOOL_TIMES=1 in the environment: per-frame encode time, mean and worst. */
    const int times = getenv("FAAC_TOOL_TIMES") != NULL;
    double t_sum = 0.0, t_max = 0.0;
    for (size_t f = 0; f < frames; f += FS) {
        int len;
        struct timespec t0, t1;
        clock_gettime(CLOCK_MONOTONIC, &t0);
#ifdef FAAC_TOOL_WRAP
        if (bits == 16) {
            len = aac_enc_encode_s16(e, pcm16 + 2 * f, au, sizeof(au));
        } else {
            len = aac_enc_encode_s24(e, pcm + 2 * f, au, sizeof(au));
        }
#else
        uint32_t w = 0;
        const void *in = bits == 16 ? (const void *)(pcm16 + 2 * f) : (const void *)(pcm + 2 * f);
        st = faac_encoder_encode(h, in, FS * 2, au, sizeof(au), &w);
        len = st == FAAC_OK ? (int)w : -1;
#endif
        clock_gettime(CLOCK_MONOTONIC, &t1);
        if (times) {
            double dt = (double)(t1.tv_sec - t0.tv_sec) * 1e6 + (double)(t1.tv_nsec - t0.tv_nsec) / 1e3;
            t_sum += dt;
            if (dt > t_max) t_max = dt;
        }
        if (len <= 0) {
            fprintf(stderr, "encode failed at frame %zu (%d)\n", f / FS, len);
            return 1;
        }
        uint8_t hdr[2] = { (uint8_t)len, (uint8_t)(len >> 8) };
        fwrite(hdr, 1, 2, out);
        fwrite(au, 1, (size_t)len, out);
        n_au++;
        total += (size_t)len;
        if ((size_t)len > max_au) {
            max_au = (size_t)len;
        }
    }
    if (fclose(out) != 0) {
        return 1;
    }
#ifdef FAAC_TOOL_WRAP
    aac_enc_close(e);
#else
    faac_encoder_close(&h);
#endif
    double kbps = n_au ? (double)total * 8.0 * rate / ((double)n_au * FS) / 1000.0 : 0.0;
    printf("frames=%zu max_au=%zu mean_kbps=%.2f", n_au, max_au, kbps);
    if (times && n_au) {
        printf(" mean_us=%.1f worst_us=%.1f worst_ratio=%.2f", t_sum / (double)n_au, t_max, t_max * (double)n_au / t_sum);
    }
#ifdef FAAC_STATS
    printf(" requant=%u zeroed=%u requant_share=%.2f%%", g_faacStats.peakRetryFrames, g_faacStats.peakZeroFrames,
           n_au ? 100.0 * g_faacStats.peakRetryFrames / (double)n_au : 0.0);
#ifdef FAAC_TOOL_PASSES
    printf(" passes=%u/%u/%u/%u", g_faacStats.peakPasses[0], g_faacStats.peakPasses[1], g_faacStats.peakPasses[2],
           g_faacStats.peakPasses[3]);
#endif
#endif
    printf("\n");
    free(pcm);
    free(pcm16);
    return 0;
}
