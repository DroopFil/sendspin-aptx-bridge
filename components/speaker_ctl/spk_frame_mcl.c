/*
 * spk_frame_mcl: see spk_frame_mcl.h and docs/SPEAKER_PROTOCOL.md.
 */

#include "spk_frame_mcl.h"

#include <string.h>

static uint8_t sum8(const uint8_t *p, size_t n)
{
    uint8_t s = 0;
    for (size_t i = 0; i < n; i++) {
        s = (uint8_t)(s + p[i]);
    }
    return s;
}

static uint16_t get_le16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

size_t spk_mcl_build(const spk_mcl_params_t *p, uint16_t cmd, const uint8_t *payload, size_t plen, uint8_t *out,
                     size_t cap)
{
    if (p == NULL || out == NULL || (payload == NULL && plen != 0)) {
        return 0;
    }
    size_t n = SPK_MCL_HDR_LEN + plen + (p->csum == SPK_CSUM_SUM8 ? 1u : 0u);
    if (cap < n || n > 0xFFFFu) {
        return 0;
    }
    memcpy(out, p->tx_marker, sizeof(p->tx_marker));
    out[5] = (uint8_t)(cmd & 0xFF);
    out[6] = (uint8_t)(cmd >> 8);
    out[7] = (uint8_t)(n & 0xFF);
    out[8] = (uint8_t)(n >> 8);
    if (plen) {
        memcpy(&out[SPK_MCL_HDR_LEN], payload, plen);
    }
    if (p->csum == SPK_CSUM_SUM8) {
        out[n - 1] = sum8(out, n - 1);
    }
    return n;
}

spk_parse_t spk_mcl_parse(const uint8_t *buf, size_t len, const spk_mcl_params_t *p, spk_frame_t *f,
                          size_t *consumed)
{
    *consumed = 0;
    size_t check = len < sizeof(p->rx_marker) ? len : sizeof(p->rx_marker);
    if (memcmp(buf, p->rx_marker, check) != 0) {
        *consumed = 1;
        return SPK_PARSE_BAD_SYNC;
    }
    if (len < SPK_MCL_HDR_LEN) {
        return SPK_PARSE_NEED_MORE;
    }
    size_t flen = get_le16(&buf[7]);
    size_t min = SPK_MCL_HDR_LEN + (p->csum == SPK_CSUM_SUM8 ? 1u : 0u);
    if (flen < min || flen > SPK_FRAME_MAX) {
        *consumed = 1;
        return SPK_PARSE_BAD_LENGTH;
    }
    if (len < flen) {
        return SPK_PARSE_NEED_MORE;
    }
    bool trailer_is_sum = flen > SPK_MCL_HDR_LEN && buf[flen - 1] == sum8(buf, flen - 1);
    f->id = get_le16(&buf[5]);
    f->frame_len = flen;
    f->payload = &buf[SPK_MCL_HDR_LEN];
    f->payload_len = flen - min;
    f->codec_flags = trailer_is_sum ? SPK_MCL_F_TRAILER_SUM : 0;
    *consumed = flen;
    if (p->csum == SPK_CSUM_SUM8 && !trailer_is_sum) {
        return SPK_PARSE_BAD_CSUM;
    }
    return SPK_PARSE_OK;
}

void spk_rx_reset(spk_rx_t *rx)
{
    rx->len = 0;
    rx->skipped = 0;
    rx->overflow = 0;
}

void spk_rx_push(spk_rx_t *rx, const uint8_t *data, size_t len)
{
    size_t room = sizeof(rx->buf) - rx->len;
    if (len > room) {
        rx->overflow += (uint32_t)(len - room);
        len = room;
    }
    memcpy(&rx->buf[rx->len], data, len);
    rx->len += len;
}

static void rx_drop(spk_rx_t *rx, size_t n)
{
    memmove(rx->buf, &rx->buf[n], rx->len - n);
    rx->len -= n;
}

spk_parse_t spk_mcl_rx_next(spk_rx_t *rx, const spk_mcl_params_t *p, spk_frame_t *f, uint8_t *out, size_t cap)
{
    while (rx->len > 0) {
        size_t consumed;
        spk_frame_t tmp;
        spk_parse_t r = spk_mcl_parse(rx->buf, rx->len, p, &tmp, &consumed);
        if (r == SPK_PARSE_NEED_MORE) {
            /* A full buffer that still holds no complete frame cannot make
             * progress: drop one octet and look for the next marker. */
            if (rx->len < sizeof(rx->buf)) {
                return SPK_PARSE_NEED_MORE;
            }
            r = SPK_PARSE_BAD_LENGTH;
            consumed = 1;
        }
        if (r == SPK_PARSE_BAD_SYNC || r == SPK_PARSE_BAD_LENGTH) {
            rx->skipped += (uint32_t)consumed;
            rx_drop(rx, consumed);
            continue;
        }
        if (consumed > cap) {
            /* Caller's buffer too small for a frame within SPK_FRAME_MAX:
             * a programming error; drop the frame rather than overrun. */
            rx->skipped += (uint32_t)consumed;
            rx_drop(rx, consumed);
            continue;
        }
        memcpy(out, rx->buf, consumed);
        rx_drop(rx, consumed);
        size_t again;
        return spk_mcl_parse(out, consumed, p, f, &again);
    }
    return SPK_PARSE_NEED_MORE;
}
