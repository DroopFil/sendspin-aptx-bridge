/*
 * Decodes a file of length-prefixed raw access units (faac_enc's output)
 * with FAAD from the same FAAC checkout, the reference decoder that needs
 * nothing installed. Writes s32le (24-bit values in int32, interleaved
 * stereo). Every unit must decode without an error and give 1024 stereo
 * frames.
 *
 *   faad_dec <in.au> <out.s32le> --rate R
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "faad3.h"

int main(int argc, char **argv)
{
    if (argc != 5 || strcmp(argv[3], "--rate") != 0) {
        fprintf(stderr, "usage: %s <in.au> <out.s32le> --rate R\n", argv[0]);
        return 2;
    }
    uint32_t rate = (uint32_t)atol(argv[4]);
    unsigned sf = rate == 48000 ? 3 : rate == 44100 ? 4 : 99;
    if (sf == 99) {
        fprintf(stderr, "rate %u not supported here\n", rate);
        return 2;
    }
    /* AudioSpecificConfig: AAC LC (2), the rate's index, two channels. */
    uint8_t asc[2] = { (uint8_t)((2u << 3) | (sf >> 1)), (uint8_t)(((sf & 1u) << 7) | (2u << 3)) };

    faad_config cfg;
    faad_config_init(&cfg, sizeof(cfg));
    cfg.stream_format = FAAD_STREAM_RAW;
    cfg.output_format = FAAD_OUTPUT_24IN32;
    faad_decoder *d = NULL;
    faad_status st = faad_decoder_open(&cfg, asc, sizeof(asc), &d);
    if (st != FAAD_OK) {
        fprintf(stderr, "faad_decoder_open: %s\n", faad_strerror(st));
        return 1;
    }
    faad_stream_info info = { .struct_size = sizeof(info) };
    faad_decoder_get_info(d, &info);
    uint8_t *pcm = malloc(info.max_output_bytes);

    FILE *in = fopen(argv[1], "rb"), *out = fopen(argv[2], "wb");
    if (in == NULL || out == NULL || pcm == NULL) {
        perror("open");
        return 1;
    }
    static uint8_t au[8192];
    size_t n = 0;
    for (;;) {
        uint8_t hdr[2];
        if (fread(hdr, 1, 2, in) != 2) {
            break;
        }
        size_t len = hdr[0] | ((size_t)hdr[1] << 8);
        if (len == 0 || len > sizeof(au) || fread(au, 1, len, in) != len) {
            fprintf(stderr, "unit %zu: bad length %zu\n", n, len);
            return 1;
        }
        uint32_t used = 0, written = 0, flags = 0;
        st = faad_decode_frame(d, au, (uint32_t)len, &used, pcm, info.max_output_bytes, &written, &flags);
        if (st != FAAD_OK) {
            fprintf(stderr, "unit %zu: %s\n", n, faad_strerror(st));
            return 1;
        }
        if (flags & (FAAD_FRAME_CONCEALED | FAAD_FRAME_DEGRADED)) {
            fprintf(stderr, "unit %zu: decoder concealed or degraded it (flags 0x%x)\n", n, (unsigned)flags);
            return 1;
        }
        if (used != len) {
            fprintf(stderr, "unit %zu: decoder used %u of %zu octets\n", n, used, len);
            return 1;
        }
        if (written != 1024u * 2u * 4u) {
            fprintf(stderr, "unit %zu: %u octets of PCM, expected %u\n", n, written, 1024u * 2u * 4u);
            return 1;
        }
        fwrite(pcm, 1, written, out);
        n++;
    }
    fclose(in);
    if (fclose(out) != 0) {
        return 1;
    }
    faad_decoder_close(&d);
    free(pcm);
    printf("decoded %zu units\n", n);
    return n > 0 ? 0 : 1;
}
