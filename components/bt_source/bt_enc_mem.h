/*
 * Internal RAM the A2DP stream still has to take for a link rate (header
 * only, host tested).
 *
 * The stream task's PCM buffer and the LDAC encoder's table copies are
 * working memory in internal RAM, and their size follows the link's rate:
 * the PCM buffer holds one packet of the level in force, a fixed number of
 * codec frames whose length in PCM frames grows with the rate, and the
 * encoder's transform tables are those of its frame length. When a stream
 * arrives at another rate than the link runs, the link switches after the
 * stream has started: the encoder is closed, which gives its memory back,
 * and opened again at the new rate, which takes its context, its tables
 * and the new PCM buffer. Whoever takes internal RAM at the stream's start
 * (the FLAC decoder) has to leave that much room first, also when it
 * decides while no encoder is open; this computes it from what the last
 * encoder opened took and what is held now.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t rate_hz;      /* rate of the last encoder opened (open or not now); 0: none yet */
    uint32_t max_frames;   /* its packet of the level in force in PCM frames (sizes the PCM buffer) */
    size_t frame_bytes;    /* PCM buffer octets per frame */
    bool pcm_internal;     /* the PCM buffer is meant for internal RAM */
    size_t pcm_held;       /* internal octets the PCM buffer holds now (0: none, or in PSRAM) */
    size_t tables_held;    /* internal octets of the encoder's table copies now */
    bool open;             /* the encoder is open now; false: closed, its context to be taken again */
    size_t ctx_bytes;      /* internal octets the encoder's opening took, tables excluded */
} bt_enc_mem_t;

typedef struct {
    size_t bytes;   /* internal octets still to be taken, in total */
    size_t block;   /* the largest of them that must be one block (the PCM buffer), 0: none */
} bt_enc_mem_need_t;

/*
 * What the stream at rate_hz will still take from the internal heap, given
 * what it holds now and tables_at_rate, the encoder's table copies for an
 * encoder at rate_hz. A buffer that shrinks counts as nothing (its room is
 * given back only after the larger one of the old rate is freed, which
 * does not help whoever allocates before that). A closed encoder's context
 * counts in full: it is opened again before the stream plays. The context
 * is taken as the same size at the new rate (the tables, which do depend
 * on the frame length, are counted on their own). Before the first encoder
 * is opened nothing is known: 0.
 */
static inline bt_enc_mem_need_t bt_enc_mem_extra(const bt_enc_mem_t *m, uint32_t rate_hz, size_t tables_at_rate)
{
    bt_enc_mem_need_t need = { 0, 0 };

    if (m == NULL || m->rate_hz == 0 || rate_hz == 0) {
        return need;
    }
    if (m->pcm_internal) {
        /* Frames per packet scale with the rate (rounded up: 44.1 to 96 kHz over-counts a little). */
        const uint64_t frames = ((uint64_t)m->max_frames * rate_hz + m->rate_hz - 1) / m->rate_hz;
        const size_t pcm = (size_t)frames * m->frame_bytes;
        if (pcm > m->pcm_held) {
            need.bytes += pcm - m->pcm_held;
            need.block = pcm;
        }
    }
    if (tables_at_rate > m->tables_held) {
        need.bytes += tables_at_rate - m->tables_held;
    }
    if (!m->open) {
        need.bytes += m->ctx_bytes;
    }
    return need;
}
