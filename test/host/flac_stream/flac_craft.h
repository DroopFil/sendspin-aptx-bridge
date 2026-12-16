/*
 * Generator of FLAC streams with every coding choice the format allows, for
 * the streaming decoder's tests. Each stream is made from a known signal, so
 * decoders are checked against the signal itself as well as against each
 * other: constant, verbatim, fixed (orders 0-4) and LPC (orders 1-32, any
 * precision and shift) subframes, both Rice coding methods, every partition
 * order the block allows, escape partitions (zero-width ones included),
 * wasted bits, every stereo assignment (the 33-bit side channel of 32-bit
 * audio included), 8 to 32 bits per sample, uncommon block sizes and
 * sample rates, fixed and variable block size.
 */

#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t sample_rate;
    uint32_t channels;        /* 1..8 (only 1 and 2 get stereo assignments) */
    uint32_t bits;            /* 4..32 */
    uint32_t frames;
    uint32_t block_size;      /* fixed block size; 0: variable, random per frame */
    uint32_t max_block;       /* variable block size: the largest drawn */
    uint64_t seed;
    int bps_in_header;        /* write the depth's frame code where one exists */
    int rate_in_header;       /* write the rate's frame code where one exists */
} craft_cfg_t;

typedef struct {
    uint8_t *data;            /* the whole stream: fLaC, STREAMINFO, frames */
    size_t len;
    size_t audio_offset;      /* first frame */
    int32_t *pcm;             /* the signal, interleaved, right-justified */
    size_t samples;           /* per channel */
    uint32_t max_block;
    /* coding choices actually written, for coverage reports */
    uint32_t n_const, n_verb, n_fixed, n_lpc, n_escape, n_escape0, n_wasted, n_method1;
    uint32_t n_assign[11];
    uint32_t max_order;
} craft_out_t;

/* Builds one stream; returns 0 on success. */
int craft_stream(const craft_cfg_t *cfg, craft_out_t *out);
void craft_free(craft_out_t *out);

#ifdef __cplusplus
}
#endif
