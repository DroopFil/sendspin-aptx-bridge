/*
 * Size of the next piece of silence the sync task writes to the audio
 * output from its scratch of zeros (sync_override/sync_task.cpp); free of
 * the library so the host tests can check it.
 *
 * The scratch is small and long silence goes out in several pieces. A
 * piece is whole frames: the output and the playtime accounting count
 * frames. The silence still owed is itself whole frames, so the last piece
 * stays whole.
 */
#pragma once

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Octets of the next piece: at most `scratch` and at most `remaining`,
 * rounded down to whole frames of `frame_bytes` (0: no frame size known,
 * no rounding). Returns 0 when nothing is owed, and when one frame is wider
 * than the scratch: such a frame cannot be written from it. */
static inline size_t ss_silence_piece(size_t remaining, size_t scratch, size_t frame_bytes)
{
    if (remaining == 0) {
        return 0;
    }
    if (frame_bytes == 0) {
        return remaining < scratch ? remaining : scratch;
    }
    if (frame_bytes > scratch) {
        return 0;
    }
    size_t piece = remaining < scratch ? remaining : scratch;
    piece -= piece % frame_bytes;
    if (piece == 0) {
        /* Less than a frame owed (not expected; the owed silence is whole
         * frames): send what is owed, as the library does. */
        piece = remaining;
    }
    return piece;
}

#ifdef __cplusplus
}
#endif
