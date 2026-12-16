/*
 * The streaming FLAC frame decoder in the player (CONFIG_SENDSPIN_PLAYER_FLAC_STREAM,
 * ss_flacdec.cpp): which decoder decodes the frames of a stream.
 *
 * micro-flac's FLACDecoder stays in charge of the stream: container,
 * stream header, and every frame the streaming decoder (components/
 * flac_stream) does not take. Its decode() is redirected at link time;
 * once the stream header is known and the stream is in scope (one or two
 * channels, 8 to 32 bits), each frame goes to the streaming decoder first
 * and, whatever it does not accept (an incomplete or damaged frame), to
 * the library with the same input. The library's frame state is idle
 * between whole frames, so the two can alternate frame by frame; once the
 * library holds a partial frame it decodes until that frame ends.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* FLACDecoder::decode() of the uint8_t output, as the player runs it
 * (called from the link-time wrapper). */
int8_t ss_flacdec_decode(void *self, const uint8_t *in, size_t n, uint8_t *out, size_t out_n, size_t *consumed,
                         size_t *samples);

/* The decoder of a stream is reset (stream end, or a codec header follows). */
void ss_flacdec_reset(void *self);

/* The streaming decoder is selected (the run-time switch). */
bool ss_flacdec_selected(void);
void ss_flacdec_select(bool stream);

/* The streaming decoder is selected and open for the current stream: the
 * library's block buffer is then needed only for a frame it hands over. */
bool ss_flacdec_active(void);

/* "fdec=stream|lib ..." for the status line. */
void ss_flacdec_status(char *buf, size_t len);

/*
 * Frame by frame, window by window, for the sync task's windowed hand-off
 * (ss_sync_window.h): available while ss_flacdec_active() and the library
 * holds no partial frame. begin: the frame at in[0, len) is parsed and
 * *frames is its block size; next: its next window, packed as decode()
 * packs, into out (at most ss_flacdec_window() frames), *frames 0 after the
 * last; end: the frame's length. A false ends the frame.
 */
bool ss_flacdec_frame_ready(void);
uint32_t ss_flacdec_window(void);
uint32_t ss_flacdec_max_block(void);  /* the stream's largest block, frames */
bool ss_flacdec_frame_begin(const uint8_t *in, size_t len, uint32_t *frames);
bool ss_flacdec_frame_next(uint8_t *out, uint32_t *frames);
bool ss_flacdec_frame_end(size_t *consumed);

#ifdef __cplusplus
}
#endif
