/*
 * ldac_enc: frame-level LDAC encoder for an A2DP source that builds its own
 * packets.
 *
 * The wrapper sits on the library layer of Sony's libldac (ldaclib_*), the
 * layer the stock ldacBT_* API calls itself, and writes the 3-octet LDAC
 * frame header exactly as ldacBT_encode() does. One call encodes one frame
 * of LDAC_ENC_FRAME_SAMPLES stereo PCM frames and returns it whole (frame
 * header included), so the caller decides how many frames go into a packet
 * and when the bit rate changes. The ldacBT_* layer is not used: it packs
 * for one fixed baseband packet size by itself, returns packets one call
 * late and keeps its own PCM ring and transport buffer (about 11 KB) for
 * work the caller already does. The host tests prove that the frames are
 * octet-identical to what the stock ldacBT_encode() produces for the same
 * input, level and level changes.
 *
 * Levels are the five frame lengths the stock encoder uses with two
 * channels (its quality modes HQ, SQ, Q0, Q1, MQ). A level change takes
 * effect with the next frame; the encoder state (filter history, frame
 * analysis) carries on, as in the stock encoder.
 *
 * Frame lengths in octets are the same at every rate, and a frame lasts as
 * long at 96 kHz as at 48 kHz (twice the samples), so the bit rate of a
 * level at 88.2 / 96 kHz is that of 44.1 / 48 kHz. The library's state and
 * stack use do not depend on the rate (sized for 256 samples at every
 * rate); the wrapper's de-interleave scratch holds one frame of the
 * largest size.
 *
 * Encoders that are open at the same time share the library's global table
 * pointers, which depend on the frame size and are set when an encoder is
 * opened or reset: two encoders at rates of different frame size must not
 * be used in turn without a reset of the one about to encode. One encoder
 * at a time holds the internal copies of the per-frame tables (the port):
 * the one opened while no other holds them; the others read the tables in
 * flash.
 */

#ifndef LDAC_ENC_H
#define LDAC_ENC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LDAC_ENC_FRAME_SAMPLES   128u   /* PCM frames per LDAC frame at 44.1 / 48 kHz */
#define LDAC_ENC_FRAME_SAMPLES_MAX 256u /* PCM frames per LDAC frame at 88.2 / 96 kHz, the largest */
#define LDAC_ENC_FRAME_MAX       330u   /* largest frame in octets (HQ, two channels) */
#define LDAC_ENC_HEADER_LEN      3u     /* LDAC frame header, part of every frame */
#define LDAC_ENC_SYNCWORD        0xAAu  /* first octet of every frame */

typedef struct ldac_enc ldac_enc_t;

typedef enum { LDAC_ENC_STEREO = 0, LDAC_ENC_DUAL_CHANNEL } ldac_enc_chmode_t;

/* Levels, best first; the values index ldac_enc_level_frame_octets(). */
typedef enum {
    LDAC_ENC_LEVEL_HQ = 0,   /* 330 octets per frame */
    LDAC_ENC_LEVEL_SQ,       /* 220 */
    LDAC_ENC_LEVEL_Q0,       /* 164 */
    LDAC_ENC_LEVEL_Q1,       /* 132 */
    LDAC_ENC_LEVEL_MQ,       /* 110 */
    LDAC_ENC_LEVELS
} ldac_enc_level_t;

/* Frame length in octets of a level, both channels, frame header included; 0 for an invalid level. */
unsigned ldac_enc_level_frame_octets(ldac_enc_level_t level);

/* PCM frames per LDAC frame at rate_hz: 128 at 44.1 / 48 kHz, 256 at 88.2 / 96 kHz; 0 for other rates. */
unsigned ldac_enc_frame_samples(uint32_t rate_hz);

/*
 * Bit rate of a level at rate_hz in bit/s (frame octets * 8 * rate / frame
 * samples, rounded down); 0 for an invalid level or rate.
 */
uint32_t ldac_enc_level_bitrate(ldac_enc_level_t level, uint32_t rate_hz);

/* Level whose frame length is `octets`; LDAC_ENC_LEVELS if none. */
ldac_enc_level_t ldac_enc_level_of_octets(unsigned octets);

/*
 * rate_hz 44100, 48000, 88200 or 96000. NULL: out of memory or unsupported
 * parameters. Allocates the context (about 2 KB of it is the de-interleave
 * scratch) and the library's state (about 12 KB in one block, the same at
 * every rate).
 */
ldac_enc_t *ldac_enc_open(uint32_t rate_hz, ldac_enc_chmode_t chmode, ldac_enc_level_t level);
void        ldac_enc_close(ldac_enc_t *e);

/*
 * As ldac_enc_open(), with everything the encoder holds while open in one
 * caller-owned block: its context (input and output scratch included), the
 * library's handle and state, and the table copies for this rate
 * (the port; while another encoder holds copies, the flash tables
 * are used and that part stays unused). The block is 8-octet aligned and
 * at least ldac_enc_block_bytes(rate_hz, chmode) octets; nothing of it is
 * freed at close, the caller frees it after ldac_enc_close(). NULL as for
 * ldac_enc_open() (a build that keeps the library's memory internal also
 * refuses a block outside internal RAM).
 */
ldac_enc_t *ldac_enc_open_block(uint32_t rate_hz, ldac_enc_chmode_t chmode, ldac_enc_level_t level, void *block,
                                size_t bytes);
/* Octets ldac_enc_open_block() needs; 0 for an unsupported rate. */
size_t ldac_enc_block_bytes(uint32_t rate_hz, ldac_enc_chmode_t chmode);

/*
 * Fresh encoder state, as after ldac_enc_open() with the same rate and
 * channel mode; the level in force is kept. Sets the library's channel
 * state up again in the block taken at open, without heap traffic; it
 * clears about 12 KB, so it is not for the task that sends packets.
 * false (the library refused the set-up): the encoder is unusable and must
 * be closed.
 */
bool ldac_enc_reset(ldac_enc_t *e);

/* Takes effect with the next frame. Between frames only (same task as encode). */
bool             ldac_enc_set_level(ldac_enc_t *e, ldac_enc_level_t level);
ldac_enc_level_t ldac_enc_level(const ldac_enc_t *e);

/* Rate the encoder was opened at; 0 for NULL. */
uint32_t ldac_enc_rate(const ldac_enc_t *e);

/*
 * Whether the encoder reads its per-frame tables from internal RAM copies
 * (the port's, and the copies could be allocated) rather
 * than from flash. The output is the same either way.
 */
bool ldac_enc_tables_internal(const ldac_enc_t *e);

/*
 * Internal heap the table copies take for an encoder at rate_hz (0 without
 * the port or for an unsupported rate), and what the copies take
 * now (one encoder holds them at a time; none when they lie in its block).
 * For callers that must leave the encoder room before it opens at another
 * rate.
 */
size_t ldac_enc_tables_bytes(uint32_t rate_hz);
size_t ldac_enc_tables_held(void);

/*
 * Encode one frame from ldac_enc_frame_samples(rate of the encoder)
 * interleaved stereo PCM frames.
 * s16: 16-bit samples. s24: 24-bit samples in int32_t (range -2^23 .. 2^23-1).
 * Returns the frame length in octets (ldac_enc_level_frame_octets()), or -1
 * (encoder error, out_cap too small, or an encoder whose reset failed).
 * No allocation, no logging.
 */
int ldac_enc_encode_s16(ldac_enc_t *e, const int16_t *pcm, uint8_t *out, size_t out_cap);
int ldac_enc_encode_s24(ldac_enc_t *e, const int32_t *pcm, uint8_t *out, size_t out_cap);

/*
 * The encoder's own one-frame input area, in internal RAM, for a caller
 * that fetches its 24-bit samples frame by frame instead of holding a
 * packet of them: write ldac_enc_frame_samples() interleaved frames as for
 * ldac_enc_encode_s24() there, then encode them with
 * ldac_enc_encode_staged_s24(), which reads them in place. NULL (and
 * *bytes 0) where the build cannot encode from that area (without
 * the port the encoder de-interleaves into it); the caller then
 * keeps its own buffer.
 */
int32_t *ldac_enc_staging_s24(ldac_enc_t *e, size_t *bytes);
int ldac_enc_encode_staged_s24(ldac_enc_t *e, uint8_t *out, size_t out_cap);

#ifdef __cplusplus
}
#endif

#endif /* LDAC_ENC_H */
