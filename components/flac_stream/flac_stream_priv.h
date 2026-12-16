/*
 * Internal declarations of the streaming FLAC frame decoder.
 */

#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * micro-flac's prediction restore (flac_stream_lpc.cpp), in place over
 * `order` history samples followed by residuals, `n` samples in all.
 * The 32-bit form chooses 32- or 64-bit arithmetic as the library does
 * (from `bps`, the coefficients and the shift) and runs the library's
 * Xtensa assembly on the ESP32; the 64-bit form is for the 33-bit side
 * channel of 32-bit stereo. `pk` (n words, or NULL): working space of the
 * split form the 32-bit form uses where the library would need its 64-bit
 * arithmetic (flac_stream_lpc.cpp).
 */
void flac_stream_restore32(int32_t *buf, size_t n, uint32_t bps, const int16_t *coefs, uint32_t order,
                           int32_t shift, uint32_t *pk);
void flac_stream_restore64(int64_t *buf, size_t n, uint32_t bps, const int16_t *coefs, uint32_t order,
                           int32_t shift, uint32_t *pk);

/* The split form alone over buf[order .. n) (for tests): the samples restored. */
size_t flac_stream_lpc_split(int32_t *buf, size_t n, const int16_t *coefs, uint32_t order, int32_t shift,
                             uint32_t *pk);

#ifdef __cplusplus
}
#endif
