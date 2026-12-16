/*
 * Packs length-prefixed raw access units into LOAS: each unit in the
 * AudioMuxElement an A2DP AAC packet carries (the reference writer of
 * test/host/codec/aac_latm_ref.c, which codec.aac_latm_stack proves equal
 * to the stack's), with the LOAS sync layer around it, so that a decoder
 * that shares no code with the encoder (ffmpeg) reads exactly the header
 * octets a sink receives.
 *
 *   faac_loas <in.au> <out.loas> --rate R
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "aac_latm_ref.h"

int main(int argc, char **argv)
{
    if (argc != 5 || strcmp(argv[3], "--rate") != 0) {
        fprintf(stderr, "usage: %s <in.au> <out.loas> --rate R\n", argv[0]);
        return 2;
    }
    unsigned sf = atol(argv[4]) == 48000 ? 3 : 4;
    FILE *in = fopen(argv[1], "rb"), *out = fopen(argv[2], "wb");
    if (in == NULL || out == NULL) {
        perror("open");
        return 1;
    }
    static uint8_t au[8192], elem[8448], loas[8448];
    size_t n = 0;
    for (;;) {
        uint8_t hdr[2];
        if (fread(hdr, 1, 2, in) != 2) {
            break;
        }
        size_t len = hdr[0] | ((size_t)hdr[1] << 8);
        if (len == 0 || len > sizeof(au) || fread(au, 1, len, in) != len) {
            return 1;
        }
        size_t el = aac_latm_ref_write(sf, 2, au, len, elem, sizeof(elem));
        size_t ll = el ? aac_loas_wrap(elem, el, loas, sizeof(loas)) : 0;
        if (ll == 0) {
            fprintf(stderr, "unit %zu: cannot pack\n", n);
            return 1;
        }
        fwrite(loas, 1, ll, out);
        n++;
    }
    fclose(in);
    return fclose(out) == 0 && n > 0 ? 0 : 1;
}
