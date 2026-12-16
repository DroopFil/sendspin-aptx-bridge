/*
 * Who may free or replace the stream's PCM buffer (header only, host
 * tested; every call is made under the stream state's lock).
 *
 * The stream task places the buffer when a stream starts and may grow it
 * while it runs; an encoder open that runs out of memory on the Bluetooth
 * task releases the buffer a finished stream left behind. Both free the
 * same pointer, so they must never run at once. The stream task takes the
 * buffer over in the same step in which it takes a start command, so there
 * is no moment in which a start has been taken but the buffer looks idle;
 * a release in progress makes the start wait until it is over, and a
 * release is refused while a stream holds the buffer.
 */
#pragma once

#include <stdbool.h>

typedef struct {
    bool stream;      /* a stream (from its start command to its end) holds the buffer */
    bool releasing;   /* a release frees it now */
} bt_pcm_own_t;

/* The stream task, taking a start command: true when it now holds the buffer; false: retry shortly. */
static inline bool bt_pcm_own_stream_begin(bt_pcm_own_t *o)
{
    if (o->releasing) {
        return false;
    }
    o->stream = true;
    return true;
}

static inline void bt_pcm_own_stream_end(bt_pcm_own_t *o)
{
    o->stream = false;
}

/* A release: true when it may free the buffer now (then bt_pcm_own_release_end()). */
static inline bool bt_pcm_own_release_begin(bt_pcm_own_t *o)
{
    if (o->stream || o->releasing) {
        return false;
    }
    o->releasing = true;
    return true;
}

static inline void bt_pcm_own_release_end(bt_pcm_own_t *o)
{
    o->releasing = false;
}
