/*
 * spk_frame: frame and parse-result types shared by every frame codec of the
 * speaker control channel, and the reassembly buffer of a received byte
 * stream. Pure C, no ESP-IDF headers: the host tests build it as it is.
 */

#ifndef SPK_FRAME_H
#define SPK_FRAME_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SPK_FRAME_MAX  512u   /* longest frame accepted from the speaker */

typedef enum {
    SPK_PARSE_OK = 0,      /* a complete frame */
    SPK_PARSE_NEED_MORE,   /* a valid beginning, the rest has not arrived */
    SPK_PARSE_BAD_SYNC,    /* the data does not start with the start marker */
    SPK_PARSE_BAD_LENGTH,  /* the length field is shorter than a header or too long */
    SPK_PARSE_BAD_CSUM,    /* checksummed variant: complete, but the sum is wrong */
} spk_parse_t;

typedef struct {
    uint32_t id;              /* command or opcode, as the codec reads it */
    const uint8_t *payload;   /* points into the parsed buffer */
    size_t payload_len;
    size_t frame_len;         /* the whole frame */
    uint8_t codec_flags;      /* the codec's own notes on the frame (SPK_MCL_F_...) */
} spk_frame_t;

/*
 * Reassembly of the byte stream: the transport delivers frames split or
 * joined at any octet. Push what arrives, then let the codec take frames
 * out until NEED_MORE.
 */
#define SPK_RX_BUF 1024u

typedef struct {
    uint8_t buf[SPK_RX_BUF];
    size_t len;
    uint32_t skipped;    /* octets dropped while looking for a start marker */
    uint32_t overflow;   /* octets dropped because the buffer was full */
} spk_rx_t;

/* Format-independent; implemented in spk_frame_mcl.c while that is the only codec. */
void spk_rx_reset(spk_rx_t *rx);
void spk_rx_push(spk_rx_t *rx, const uint8_t *data, size_t len);

#endif /* SPK_FRAME_H */
