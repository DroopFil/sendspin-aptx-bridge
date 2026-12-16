/*
 * Feed the PCM a reference stream was made from to the frame-level wrapper
 * (ldac_enc) and compare its frames with the reference, octet for octet.
 *
 *   ldac_enc_compare --rate 44100|48000|88200|96000 --fmt s16|s24 [--level <l> --min-seconds <s>]
 *                    <in.pcm> <ref.ldac> <ref.idx> [<in.pcm> <ref.ldac> <ref.idx>]...
 *
 * The reference index (ldacenc_ref --index) gives the length of every
 * frame. The wrapper is opened at the level of the first frame and changed
 * to the level of a frame's length right before that frame, so a reference
 * whose quality mode was changed at a packet boundary is followed at exactly
 * the same frame. Every frame of the reference must be equal.
 *
 * s16: 16-bit little endian input. s24: packed 24-bit little endian input,
 * fed to the wrapper as int32_t (ldac_enc_encode_s24), which also proves the
 * wrapper's 32-bit input path against the library's packed 24-bit one.
 *
 * --level / --min-seconds: require at least that much audio compared at
 * that level (hq, sq, q0, q1, mq) over all files.
 * --block: the wrapper opens in one caller-owned block
 * (ldac_enc_open_block()), the form the codec back end uses.
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ldac_enc.h"

static void *s_block;   /* --block: large enough for every rate and channel mode */
static size_t s_block_bytes;

static const char *const s_names[LDAC_ENC_LEVELS] = { "hq", "sq", "q0", "q1", "mq" };

static int usage(void)
{
    fprintf(stderr, "usage: ldac_enc_compare --rate 44100|48000|88200|96000 --fmt s16|s24\n"
                    "                        [--level <l> --min-seconds <s>] [--block] <in.pcm> <ref.ldac> <ref.idx> [...]\n");
    return 2;
}

static int compare_one(uint32_t rate, int s24, const char *pcm_path, const char *ref_path, const char *idx_path,
                       unsigned long frames_at[LDAC_ENC_LEVELS])
{
    FILE *fp = fopen(pcm_path, "rb"), *fr = fopen(ref_path, "rb"), *fi = fopen(idx_path, "r");
    if (fp == NULL || fr == NULL || fi == NULL) {
        fprintf(stderr, "%s / %s / %s: %s\n", pcm_path, ref_path, idx_path, strerror(errno));
        return 1;
    }
    const size_t wl = s24 ? 3 : 2;
    const unsigned fs = ldac_enc_frame_samples(rate);
    unsigned char raw[LDAC_ENC_FRAME_SAMPLES_MAX * 2 * 3];
    int16_t pcm16[LDAC_ENC_FRAME_SAMPLES_MAX * 2];
    int32_t pcm24[LDAC_ENC_FRAME_SAMPLES_MAX * 2];
    uint8_t ref[LDAC_ENC_FRAME_MAX], got[LDAC_ENC_FRAME_MAX + 16];
    ldac_enc_t *e = NULL;
    long frame, packet, len;
    unsigned long n = 0, changes = 0;
    int rc = 0;

    while (fscanf(fi, "%ld %ld %ld", &frame, &packet, &len) == 3) {
        ldac_enc_level_t lvl = ldac_enc_level_of_octets((unsigned)len);
        if (frame != (long)n || lvl == LDAC_ENC_LEVELS) {
            fprintf(stderr, "%s: bad index line for frame %lu\n", idx_path, n);
            rc = 1;
            break;
        }
        if (e == NULL) {
            e = s_block != NULL ? ldac_enc_open_block(rate, LDAC_ENC_STEREO, lvl, s_block, s_block_bytes)
                                : ldac_enc_open(rate, LDAC_ENC_STEREO, lvl);
            if (e == NULL) {
                fprintf(stderr, "ldac_enc_open failed\n");
                rc = 1;
                break;
            }
        } else if (lvl != ldac_enc_level(e)) {
            if (!ldac_enc_set_level(e, lvl)) {
                fprintf(stderr, "ldac_enc_set_level(%s) failed at frame %lu\n", s_names[lvl], n);
                rc = 1;
                break;
            }
            changes++;
        }
        if (fread(raw, 1, fs * 2 * wl, fp) != fs * 2 * wl ||
            fread(ref, 1, (size_t)len, fr) != (size_t)len) {
            fprintf(stderr, "%s: input ends before frame %lu\n", pcm_path, n);
            rc = 1;
            break;
        }
        int out;
        if (s24) {
            for (unsigned i = 0; i < fs * 2; i++) {
                uint32_t u = (uint32_t)raw[3 * i] | ((uint32_t)raw[3 * i + 1] << 8) | ((uint32_t)raw[3 * i + 2] << 16);
                pcm24[i] = (int32_t)(u ^ 0x800000u) - 0x800000;   /* sign-extend 24 bits */
            }
            out = ldac_enc_encode_s24(e, pcm24, got, sizeof(got));
        } else {
            for (unsigned i = 0; i < fs * 2; i++) {
                pcm16[i] = (int16_t)(uint16_t)(raw[2 * i] | (raw[2 * i + 1] << 8));
            }
            out = ldac_enc_encode_s16(e, pcm16, got, sizeof(got));
        }
        if (out != len || memcmp(got, ref, (size_t)len) != 0) {
            int at = -1;
            for (long i = 0; out == len && i < len; i++) {
                if (got[i] != ref[i]) {
                    at = (int)i;
                    break;
                }
            }
            fprintf(stderr, "%s: frame %lu (packet %ld, %s) differs: %d octets, reference %ld, first difference at %d\n",
                    ref_path, n, packet, s_names[lvl], out, len, at);
            rc = 1;
            break;
        }
        frames_at[lvl]++;
        n++;
    }
    if (rc == 0 && n == 0) {
        fprintf(stderr, "%s: no frames\n", idx_path);
        rc = 1;
    }
    if (rc == 0) {
        printf("%s: %lu frames equal (%.1f s), %lu level changes\n", ref_path, n,
               (double)n * fs / rate, changes);
    }
    ldac_enc_close(e);
    fclose(fp);
    fclose(fr);
    fclose(fi);
    return rc;
}

int main(int argc, char *argv[])
{
    uint32_t rate = 0;
    int s24 = -1, level = -1;
    double min_s = 0;
    int i = 1;

    for (; i < argc && strncmp(argv[i], "--", 2) == 0; i++) {
        if (strcmp(argv[i], "--block") == 0) {
            const size_t st = ldac_enc_block_bytes(96000, LDAC_ENC_STEREO);
            const size_t dual = ldac_enc_block_bytes(96000, LDAC_ENC_DUAL_CHANNEL);
            s_block_bytes = ((st > dual ? st : dual) + 7u) & ~(size_t)7u;
            s_block = aligned_alloc(8, s_block_bytes);
            if (s_block == NULL) {
                return 1;
            }
            continue;
        }
        if (i + 1 >= argc) {
            return usage();
        }
        if (strcmp(argv[i], "--rate") == 0) {
            rate = (uint32_t)atol(argv[++i]);
        } else if (strcmp(argv[i], "--fmt") == 0) {
            const char *f = argv[++i];
            s24 = strcmp(f, "s24") == 0 ? 1 : strcmp(f, "s16") == 0 ? 0 : -1;
        } else if (strcmp(argv[i], "--level") == 0) {
            const char *l = argv[++i];
            for (int k = 0; k < LDAC_ENC_LEVELS; k++) {
                if (strcmp(l, s_names[k]) == 0) {
                    level = k;
                }
            }
        } else if (strcmp(argv[i], "--min-seconds") == 0) {
            min_s = atof(argv[++i]);
        } else {
            return usage();
        }
    }
    if (ldac_enc_frame_samples(rate) == 0 || s24 < 0 || (argc - i) < 3 || (argc - i) % 3 != 0 ||
        (min_s > 0 && level < 0)) {
        return usage();
    }

    unsigned long frames_at[LDAC_ENC_LEVELS] = { 0 };
    int rc = 0;
    for (; i < argc; i += 3) {
        rc |= compare_one(rate, s24, argv[i], argv[i + 1], argv[i + 2], frames_at);
    }
    if (rc == 0 && s_block != NULL) {
        printf("in a block of %zu octets\n", ldac_enc_block_bytes(rate, LDAC_ENC_STEREO));
    }
    free(s_block);
    if (rc == 0 && level >= 0) {
        double s = (double)frames_at[level] * ldac_enc_frame_samples(rate) / rate;
        printf("%.1f s compared at %s\n", s, s_names[level]);
        if (s < min_s) {
            fprintf(stderr, "only %.1f s at %s, %.1f s required\n", s, s_names[level], min_s);
            rc = 1;
        }
    }
    return rc;
}
