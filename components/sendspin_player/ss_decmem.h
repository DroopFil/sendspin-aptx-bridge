/*
 * Where the FLAC decoder's working memory goes (header only, host tested).
 *
 * The decoder reads and writes its block of samples and the output buffer
 * for every sample of a block. In internal RAM that costs about half the
 * processor time per byte it costs in PSRAM, where the network receive,
 * the decoder and the encoder share the cache and the bus. Internal RAM is
 * scarce, though, and the encoder's working memory comes first: the
 * buffers are placed at the stream's start, before the Bluetooth link has
 * moved to the stream's rate, and the link's switch then allocates the
 * encoder's buffers for that rate. So a decoder buffer goes inside only
 * when it is not larger than a set limit (which decides the block sizes
 * that qualify) and the internal heap keeps, after it, the room the
 * encoder will still take at the stream's rate plus a set floor for the
 * radio stacks; and only when the encoder's largest buffer still finds a
 * block. Everything else goes to PSRAM, and to internal RAM only when
 * PSRAM cannot hold it.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>

typedef struct {
    size_t max_internal;  /* largest buffer that may go internal, bytes; 0: none */
    size_t reserve;       /* internal free bytes that must remain beside the encoder's needs */
} ss_decmem_cfg_t;

/* The internal heap as the decision sees it. */
typedef struct {
    size_t free;           /* free internal bytes now */
    size_t largest;        /* largest free internal block now */
    size_t encoder;        /* internal bytes the A2DP stream will still take at the stream's rate */
    size_t encoder_block;  /* the largest of them that must be one block; 0: none */
} ss_decmem_heap_t;

/*
 * True when a buffer of `size` bytes should be taken from internal RAM.
 * `then` is internal RAM wanted right after this buffer by a more valuable
 * one (0: none): this buffer is placed only if that one still fits too.
 * The encoder's block is checked against what remains of the largest
 * block, as if this buffer were cut from it (the allocator's choice is not
 * known, so the check is on the safe side).
 */
static inline bool ss_decmem_internal(const ss_decmem_cfg_t *cfg, size_t size, size_t then,
                                      const ss_decmem_heap_t *heap)
{
    if (cfg == NULL || heap == NULL || size == 0 || size > cfg->max_internal) {
        return false;
    }
    if (size > heap->largest || size > heap->free) {
        return false;
    }
    if (heap->encoder_block != 0 && heap->largest - size < heap->encoder_block) {
        return false;
    }
    return heap->free - size >= cfg->reserve + heap->encoder + then;
}

/*
 * The decoder's block of samples for an output buffer of `out_bytes`: the
 * output buffer holds one block of packed 24-bit stereo frames (6 bytes)
 * plus one spare frame; the block holds 4 bytes per sample (8 per frame).
 * Block sizes are multiples of 16 frames, which drops the spare frame. The
 * block is allocated after the output buffer and saves more, so the output
 * buffer leaves room for it.
 */
static inline size_t ss_decmem_block_for_output(size_t out_bytes)
{
    return (out_bytes / 6 & ~(size_t)15) * 8;
}

/*
 * Internal RAM the output buffer of `out_bytes` leaves free after it for
 * the decoder's block: with the streaming decoder (`stream`) there is no
 * block in internal RAM (the library's block, used only for frames the
 * streaming decoder hands over, always goes to PSRAM), so nothing.
 */
static inline size_t ss_decmem_out_then(size_t out_bytes, bool stream)
{
    return stream ? 0 : ss_decmem_block_for_output(out_bytes);
}

/*
 * What the decoder holds and where, for the status and for the release at
 * the end of a stream. The allocator hooks report every large allocation
 * and every free; the release at a stream's end gives back whatever is
 * still held.
 */
typedef enum { SS_DECMEM_NONE = 0, SS_DECMEM_INTERNAL, SS_DECMEM_PSRAM } ss_decmem_where_t;

/* Large FLAC allocations a decoder holds at most: the block and, for some streams, the side channel. */
#define SS_DECMEM_LARGE_MAX 2

typedef struct {
    void *large[SS_DECMEM_LARGE_MAX];  /* large FLAC allocations outstanding; [0] is the block */
    ss_decmem_where_t block_at;        /* where the block is; NONE while there is none */
    ss_decmem_where_t out_at;          /* the output buffer: where its allocation went; NONE once released */
} ss_decmem_track_t;

/* A large FLAC allocation; the first one a decoder makes is its block. */
static inline void ss_decmem_track_flac_alloc(ss_decmem_track_t *t, void *p, bool internal)
{
    if (p == NULL) {
        return;
    }
    for (int i = 0; i < SS_DECMEM_LARGE_MAX; i++) {
        if (t->large[i] == NULL) {
            t->large[i] = p;
            if (i == 0) {
                t->block_at = internal ? SS_DECMEM_INTERNAL : SS_DECMEM_PSRAM;
            }
            return;
        }
    }
}

/* Any FLAC free; only the large allocations are tracked. */
static inline void ss_decmem_track_flac_free(ss_decmem_track_t *t, void *p)
{
    if (p == NULL) {
        return;
    }
    for (int i = 0; i < SS_DECMEM_LARGE_MAX; i++) {
        if (t->large[i] == p) {
            t->large[i] = NULL;
            if (i == 0) {
                t->block_at = SS_DECMEM_NONE;
            }
        }
    }
}

static inline void ss_decmem_track_out(ss_decmem_track_t *t, bool ok, bool internal)
{
    t->out_at = !ok ? SS_DECMEM_NONE : (internal ? SS_DECMEM_INTERNAL : SS_DECMEM_PSRAM);
}

/*
 * At the end of a stream (the decoder task going idle, whatever ended the
 * stream: its end, a new format, a goodbye, an error): whether the decoder
 * has to be replaced so that its large buffers are freed (the library
 * keeps them from one stream to the next), and whether the output buffer
 * has to be given back.
 */
static inline bool ss_decmem_track_need_new_decoder(const ss_decmem_track_t *t)
{
    for (int i = 0; i < SS_DECMEM_LARGE_MAX; i++) {
        if (t->large[i] != NULL) {
            return true;
        }
    }
    return false;
}

static inline bool ss_decmem_track_need_out_release(const ss_decmem_track_t *t)
{
    return t->out_at != SS_DECMEM_NONE;
}

/* After the release: the output buffer is given back. */
static inline void ss_decmem_track_out_released(ss_decmem_track_t *t)
{
    t->out_at = SS_DECMEM_NONE;
}

/* A new decoder task (client start): nothing of an earlier one is held. */
static inline void ss_decmem_track_reset(ss_decmem_track_t *t)
{
    for (int i = 0; i < SS_DECMEM_LARGE_MAX; i++) {
        t->large[i] = NULL;
    }
    t->block_at = SS_DECMEM_NONE;
    t->out_at = SS_DECMEM_NONE;
}
