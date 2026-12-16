/*
 * Compares two s32le PCM files (interleaved stereo, 24-bit values in int32):
 *
 *   pcm_cmp <a> <b> [--min-snr dB] [--frames N] [--skip N] [--delay N] [--b32]
 *
 * --delay: b lags a by N frames (a decoder's output against the encoder's
 * input); frame i of a is compared with frame i + N of b.
 * --b32: b holds full-scale 32-bit samples (ffmpeg's pcm_s32le), which are
 * divided by 256 before the comparison.
 * Prints the signal-to-difference ratio of b against a over the common
 * length (or the first N frames, after skipping N frames). Fails below
 * --min-snr, or when the lengths differ by more than one 1024-frame block
 * (the second decoder may hold back the last block).
 */

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int32_t *load(const char *path, size_t *frames)
{
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        perror(path);
        return NULL;
    }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    int32_t *p = malloc((size_t)n + 8);
    if (p == NULL || fread(p, 1, (size_t)n, f) != (size_t)n) {
        fclose(f);
        return NULL;
    }
    fclose(f);
    *frames = (size_t)n / 8;
    return p;
}

int main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, "usage: %s <a> <b> [--min-snr dB] [--frames N] [--skip N]\n", argv[0]);
        return 2;
    }
    double min_snr = -1e9;
    size_t lim = 0, skip = 0;
    int b32 = 0;
    size_t delay = 0;
    for (int i = 3; i < argc; i++) {
        if (strcmp(argv[i], "--b32") == 0) { b32 = 1; continue; }
        if (i + 1 >= argc) break;
        if (strcmp(argv[i], "--min-snr") == 0) min_snr = atof(argv[i + 1]);
        else if (strcmp(argv[i], "--frames") == 0) lim = (size_t)atol(argv[i + 1]);
        else if (strcmp(argv[i], "--skip") == 0) skip = (size_t)atol(argv[i + 1]);
        else if (strcmp(argv[i], "--delay") == 0) delay = (size_t)atol(argv[i + 1]);
        i++;
    }
    size_t na, nb;
    int32_t *a = load(argv[1], &na), *b = load(argv[2], &nb);
    if (a == NULL || b == NULL) {
        return 1;
    }
    if (delay >= nb) {
        return 1;
    }
    b += 2 * delay;
    nb -= delay;
    size_t n = na < nb ? na : nb;
    if ((na > nb ? na - nb : nb - na) > 1024 + delay) {
        fprintf(stderr, "lengths differ: %zu and %zu frames\n", na, nb);
        return 1;
    }
    if (lim && skip + lim < n) {
        n = skip + lim;
    }
    double sig = 0, diff = 0;
    for (size_t i = 2 * skip; i < 2 * n; i++) {
        double bv = b32 ? (double)b[i] / 256.0 : (double)b[i];
        double d = bv - (double)a[i];
        sig += (double)a[i] * (double)a[i];
        diff += d * d;
    }
    double snr = diff > 0 ? 10.0 * log10(sig / diff) : 999.0;
    printf("frames=%zu snr=%.2f dB\n", n - skip, snr);
    return snr >= min_snr ? 0 : 1;
}
