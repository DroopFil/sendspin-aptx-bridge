/*
 * spk_frame_mcl: the "marker, command, length" frame codec. Builds
 * requests and cuts frames out of a received byte stream. The
 * start markers and the checksum variant are parameters supplied by the
 * driver; the codec holds no constants of any speaker. Pure C, no ESP-IDF
 * headers: the host tests build it as it is.
 *
 * Frame layout (see docs/SPEAKER_PROTOCOL.md):
 *
 *   offset 0..4  start marker: one towards the speaker (tx_marker), another
 *                from the speaker (rx_marker)
 *   offset 5..6  command, little-endian
 *   offset 7..8  length of the whole frame in octets, little-endian
 *   offset 9..   payload
 *   last octet   only in the checksummed variant: 8-bit sum of every
 *                octet before it (counted in the length)
 *
 * Which requests may be sent at all, and with which payload, is decided by
 * the sending layer (spk_link.c) and the driver's encoders, not here.
 */

#ifndef SPK_FRAME_MCL_H
#define SPK_FRAME_MCL_H

#include "spk_frame.h"

#define SPK_MCL_HDR_LEN        9u
#define SPK_MCL_F_TRAILER_SUM  0x01u   /* codec_flags: last octet equals the sum of the octets before it */

typedef enum {
    SPK_CSUM_NONE = 0,   /* no trailing checksum */
    SPK_CSUM_SUM8,       /* trailing 8-bit sum, counted in the length */
} spk_csum_t;

typedef struct {
    uint8_t tx_marker[5];   /* start of a frame towards the speaker */
    uint8_t rx_marker[5];   /* start of a frame from the speaker */
    uint8_t csum;           /* spk_csum_t */
} spk_mcl_params_t;

/*
 * Writes the frame for cmd with payload (plen octets, may be 0) into out.
 * Returns the frame length, or 0 if cap is too small or payload is NULL
 * with plen non-zero.
 */
size_t spk_mcl_build(const spk_mcl_params_t *p, uint16_t cmd, const uint8_t *payload, size_t plen, uint8_t *out,
                     size_t cap);

/*
 * Parses the frame at the start of buf (len octets) as sent by the speaker.
 * *consumed is how many octets to drop before the next attempt: the frame
 * length after OK and BAD_CSUM, 1 after BAD_SYNC and BAD_LENGTH (search for
 * the next start marker from the following octet), 0 after NEED_MORE.
 * f is filled after OK and BAD_CSUM.
 */
spk_parse_t spk_mcl_parse(const uint8_t *buf, size_t len, const spk_mcl_params_t *p, spk_frame_t *f,
                          size_t *consumed);

/*
 * Takes the next frame out of rx and copies it into out (cap octets, at
 * least SPK_FRAME_MAX); f->payload then points into out. Returns OK or
 * BAD_CSUM when a frame was taken, NEED_MORE when no complete frame is
 * left. Octets that cannot start a frame are dropped and counted.
 */
spk_parse_t spk_mcl_rx_next(spk_rx_t *rx, const spk_mcl_params_t *p, spk_frame_t *f, uint8_t *out, size_t cap);

#endif /* SPK_FRAME_MCL_H */
